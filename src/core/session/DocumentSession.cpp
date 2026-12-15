#include "core/session/DocumentSession.h"

#include "core/pdf/MuContext.h"
#include "core/pdf/PdfContent.h"
#include "core/pdf/PdfForms.h"
#include "core/session/DocumentCommand.h"
#include "core/session/EditCommands.h"
#include "core/util/Logging.h"

#include <QFileInfo>

#include <cmath>

namespace sweet::core {

void DocumentCommand::notifyPageChanged(int pageIndex)
{
    if (!m_session)
        return;
    // The undo stack owns the modified flag; marking it here as well made
    // undo-to-clean leave the document looking unsaved (or vice versa).
    m_session->invalidatePage(pageIndex);
}

DocumentSession::DocumentSession(QObject *parent)
    : QObject(parent)
    , m_renderQueue(new RenderQueue(this))
    , m_undoStack(new QUndoStack(this))
{
    // Bounded history: structural steps hold whole-document snapshots, so an
    // unbounded stack is an unbounded memory claim on a long session.
    m_undoStack->setUndoLimit(100);
    connect(m_undoStack, &QUndoStack::cleanChanged, this,
            [this](bool) { refreshModified(); });
}

void DocumentSession::refreshModified()
{
    publishStructureNotice();
    const bool modified = !m_undoStack->isClean() || m_dirtyOutsideStack;
    if (modified == m_modified)
        return;
    m_modified = modified;
    Q_EMIT modifiedChanged(m_modified);
}

DocumentSession::~DocumentSession() = default;

bool DocumentSession::load(const QString &path, const QString &password, QString *errorMessage)
{
    std::shared_ptr<PdfDocument> document;
    try {
        document = PdfDocument::open(path, password);
    } catch (const MuError &failure) {
        if (errorMessage)
            *errorMessage = failure.details();
        return false;
    } catch (const std::exception &failure) {
        if (errorMessage)
            *errorMessage = QString::fromUtf8(failure.what());
        return false;
    }

    m_currentPage = 0;
    m_rotation = 0;
    m_loadPassword = password;
    adoptDocument(std::move(document), path, true);
    publishStructureNotice();

    qCInfo(lcPdf) << "Opened" << path << "with" << m_document->pageCount() << "pages";
    return true;
}

void DocumentSession::takeDocument(std::shared_ptr<PdfDocument> document, const QString &path)
{
    m_loadPassword.clear();
    adoptDocument(std::move(document), path, true);
    if (path.isEmpty()) {
        m_dirtyOutsideStack = true;
        refreshModified();
    }
}

bool DocumentSession::convertToGrayscale(QString *errorMessage)
{
    if (!m_document || !m_document->isPdf()) {
        if (errorMessage)
            *errorMessage = tr("Only PDF files can be converted to grayscale.");
        return false;
    }
    return applyStructuralEdit(tr("Grayscale"),
                               [](PdfDocument &document) { document.convertToGrayscale(); },
                               errorMessage);
}

void DocumentSession::adoptDocument(std::shared_ptr<PdfDocument> document, const QString &path,
                                    bool resetHistory, bool preserveViewState)
{
    m_document = std::move(document);
    m_filePath = path;
    if (!preserveViewState) {
        m_selectedAnnotation = 0;
        m_selectedAnnotationPage = -1;
        m_structureNotified = false;
    }

    if (resetHistory) {
        m_undoStack->clear();
        m_dirtyOutsideStack = false;
        ++m_mergeGeneration;
    }

    m_currentPage = qBound(0, m_currentPage, qMax(0, pageCount() - 1));
    if (m_selectedAnnotationPage >= pageCount())
        setSelectedAnnotation(-1, 0);
    m_renderQueue->setDocument(m_document);

    Q_EMIT documentChanged();
    Q_EMIT currentPageChanged(m_currentPage);
    Q_EMIT annotationsChanged(-1);
    Q_EMIT formsChanged(-1);
    Q_EMIT outlineChanged();
    refreshModified();
}

// --- Saving ----------------------------------------------------------------

bool DocumentSession::save(QString *errorMessage)
{
    if (!m_document) {
        if (errorMessage)
            *errorMessage = tr("There is no document to save.");
        return false;
    }
    if (m_filePath.isEmpty()) {
        if (errorMessage)
            *errorMessage = tr("This document has never been saved. Use Save As.");
        return false;
    }

    // Incremental where MuPDF allows it: faster on large files and leaves
    // original bytes (and signatures over them) untouched. Memory-backed or
    // structurally rewritten documents must do a full save.
    SaveOptions options;
    options.incremental = m_document->canSaveIncrementally();
    return saveAs(m_filePath, options, false, errorMessage);
}

bool DocumentSession::saveAs(const QString &path, const SaveOptions &options, bool asCopy,
                             QString *errorMessage)
{
    if (!m_document) {
        if (errorMessage)
            *errorMessage = tr("There is no document to save.");
        return false;
    }

    try {
        m_document->saveToFile(path, options);
    } catch (const MuError &failure) {
        if (errorMessage)
            *errorMessage = failure.details();
        return false;
    } catch (const std::exception &failure) {
        if (errorMessage)
            *errorMessage = QString::fromUtf8(failure.what());
        return false;
    }

    if (!asCopy) {
        // The saved file is now the document's identity, and the history so far is
        // the history of a file that matches what is on disk.
        m_filePath = path;
        m_dirtyOutsideStack = false;
        ++m_mergeGeneration; // Edits after a save never merge across it.
        m_undoStack->setClean();
        refreshModified();
    }

    publishStructureNotice();
    Q_EMIT savedTo(path);
    return true;
}

// --- Annotations -----------------------------------------------------------

bool DocumentSession::addAnnotation(const AnnotationSpec &spec, const QString &commandText)
{
    if (!m_document || !m_document->isPdf() || spec.pageIndex < 0
        || spec.pageIndex >= pageCount() || spec.type == AnnotationType::Link
        || spec.type == AnnotationType::Widget || spec.type == AnnotationType::Other)
        return false;

    const QString text = commandText.isEmpty()
        ? tr("Add %1").arg(annotations::displayName(spec.type).toLower())
        : commandText;
    m_undoStack->push(new AddAnnotationCommand(this, spec, text));
    return true;
}

bool DocumentSession::removeAnnotation(const Annotation &annotation)
{
    if (!m_document || !m_document->isPdf() || annotation.objectNumber == 0)
        return false;
    bool exists = false;
    for (const Annotation &candidate : annotationsOnPage(annotation.pageIndex))
        exists = exists || candidate.objectNumber == annotation.objectNumber;
    if (!exists)
        return false;

    m_undoStack->push(new RemoveAnnotationCommand(this, annotation));
    return true;
}

bool DocumentSession::modifyAnnotation(const Annotation &before, const QColor &color,
                                       qreal opacity, const QString &contents)
{
    if (!m_document || !m_document->isPdf() || before.objectNumber == 0)
        return false;
    if (before.color == color && qFuzzyCompare(before.opacity, opacity)
        && before.contents == contents) {
        return false;
    }

    m_undoStack->push(new ModifyAnnotationCommand(
        this, before, color, opacity, contents,
        tr("Edit %1").arg(annotations::displayName(before.type).toLower()), m_mergeGeneration));
    return true;
}

bool DocumentSession::setAnnotationResolved(int pageIndex, int objectNumber, bool resolved)
{
    if (!m_document || !m_document->isPdf() || objectNumber == 0)
        return false;
    QString previous;
    bool exists = false;
    for (const Annotation &annotation : annotationsOnPage(pageIndex)) {
        if (annotation.objectNumber == objectNumber) {
            previous = annotation.state;
            exists = true;
            if (annotation.resolved == resolved)
                return false;
            break;
        }
    }
    if (!exists)
        return false;
    m_undoStack->push(new AnnotationStateCommand(
        this, pageIndex, objectNumber, previous,
        resolved ? QStringLiteral("Completed") : QStringLiteral("None"),
        resolved ? tr("Resolve comment") : tr("Reopen comment")));
    return true;
}

bool DocumentSession::writeAnnotationState(int pageIndex, int objectNumber,
                                           const QString &state)
{
    if (!m_document)
        return false;
    const bool changed = annotations::setState(*m_document, pageIndex, objectNumber, state);
    if (changed) {
        invalidatePage(pageIndex);
        Q_EMIT annotationsChanged(pageIndex);
    }
    return changed;
}

bool DocumentSession::setAnnotationFlags(int pageIndex, int objectNumber, bool print, bool hidden)
{
    if (!m_document || !m_document->isPdf() || objectNumber == 0)
        return false;
    // The current values are read back rather than trusted from the caller:
    // undo must restore what is actually in the document, and a toggle that
    // changes nothing must not land on the undo stack.
    for (const Annotation &annotation : annotationsOnPage(pageIndex)) {
        if (annotation.objectNumber != objectNumber)
            continue;
        if (!annotation.editable || (annotation.print == print && annotation.hidden == hidden))
            return false;
        m_undoStack->push(new AnnotationFlagsCommand(this, pageIndex, objectNumber,
                                                     annotation.print, annotation.hidden, print,
                                                     hidden, tr("Change annotation flags")));
        return true;
    }
    return false;
}

bool DocumentSession::writeAnnotationFlags(int pageIndex, int objectNumber, bool print,
                                           bool hidden)
{
    if (!m_document)
        return false;
    const bool changed = annotations::setFlags(*m_document, pageIndex, objectNumber, print, hidden);
    if (changed) {
        invalidatePage(pageIndex);
        Q_EMIT annotationsChanged(pageIndex);
    }
    return changed;
}

QList<Annotation> DocumentSession::annotationsOnPage(int pageIndex) const
{
    if (!m_document || !m_document->isPdf())
        return {};
    return annotations::onPage(*m_document, pageIndex);
}

bool DocumentSession::setDocumentInfo(const DocumentInfo &info, QString *errorMessage)
{
    if (!m_document || !m_document->isPdf()) {
        if (errorMessage)
            *errorMessage = tr("Only PDF files store a title, author and subject.");
        return false;
    }

    const DocumentInfo &current = m_document->info();
    if (current.title == info.title && current.author == info.author
        && current.subject == info.subject && current.keywords == info.keywords
        && current.creator == info.creator && current.producer == info.producer
        && current.creationDate == info.creationDate
        && current.modificationDate == info.modificationDate) {
        return true;
    }

    try {
        m_undoStack->push(
            new SetInfoCommand(this, current, info, tr("Edit description"), m_mergeGeneration));
    } catch (const MuError &failure) {
        if (errorMessage)
            *errorMessage = failure.details();
        return false;
    }
    return true;
}

void DocumentSession::setSelectedAnnotation(int pageIndex, int objectNumber)
{
    if (m_selectedAnnotationPage == pageIndex && m_selectedAnnotation == objectNumber)
        return;

    m_selectedAnnotationPage = pageIndex;
    m_selectedAnnotation = objectNumber;
    Q_EMIT selectedAnnotationChanged(pageIndex, objectNumber);
}

void DocumentSession::setMarkupColor(const QColor &color)
{
    if (!color.isValid() || color == m_markupColor)
        return;
    m_markupColor = color;
    Q_EMIT markupStyleChanged();
}

void DocumentSession::setMarkupOpacity(qreal opacity)
{
    if (!std::isfinite(opacity))
        return;
    const qreal clamped = qBound(0.05, opacity, 1.0);
    if (qFuzzyCompare(clamped, m_markupOpacity))
        return;
    m_markupOpacity = clamped;
    Q_EMIT markupStyleChanged();
}

void DocumentSession::setMarkupBorderWidth(qreal width)
{
    if (!std::isfinite(width))
        return;
    const qreal clamped = qBound(0.5, width, 12.0);
    if (qFuzzyCompare(clamped, m_markupBorderWidth))
        return;
    m_markupBorderWidth = clamped;
    Q_EMIT markupStyleChanged();
}

void DocumentSession::setMarkupFill(const QColor &color)
{
    if (color == m_markupFill)
        return;
    m_markupFill = color;
    Q_EMIT markupStyleChanged();
}

void DocumentSession::setMarkupFontSize(qreal points)
{
    if (!std::isfinite(points))
        return;
    const qreal clamped = qBound(6.0, points, 72.0);
    if (qFuzzyCompare(clamped, m_markupFontSize))
        return;
    m_markupFontSize = clamped;
    Q_EMIT markupStyleChanged();
}

void DocumentSession::setCustomStamp(const QImage &image)
{
    m_customStamp = image;
    Q_EMIT markupStyleChanged();
}

void DocumentSession::setNightMode(bool on)
{
    if (on == m_nightMode)
        return;
    m_nightMode = on;
    Q_EMIT nightModeChanged(m_nightMode);
}

void DocumentSession::setLineEndStyle(LineEnding style)
{
    if (style == m_lineEndStyle)
        return;
    m_lineEndStyle = style;
    Q_EMIT markupStyleChanged();
}

void DocumentSession::setStampIconName(const QString &name)
{
    const bool hadImage = !m_customStamp.isNull();
    m_customStamp = QImage();
    if (name.isEmpty() || name == m_stampIconName) {
        if (hadImage)
            Q_EMIT markupStyleChanged();
        return;
    }
    m_stampIconName = name;
    Q_EMIT markupStyleChanged();
}

void DocumentSession::setAuthor(const QString &author)
{
    m_author = author;
}

int DocumentSession::createAnnotation(const AnnotationSpec &spec)
{
    if (!m_document)
        return 0;

    const int objectNumber = annotations::add(*m_document, spec);
    if (objectNumber != 0) {
        invalidatePage(spec.pageIndex);
        Q_EMIT annotationsChanged(spec.pageIndex);
    }
    return objectNumber;
}

bool DocumentSession::deleteAnnotation(int pageIndex, int objectNumber)
{
    if (!m_document)
        return false;

    const bool removed = annotations::remove(*m_document, pageIndex, objectNumber);
    if (removed) {
        if (m_selectedAnnotation == objectNumber)
            setSelectedAnnotation(-1, 0);
        invalidatePage(pageIndex);
        Q_EMIT annotationsChanged(pageIndex);
    }
    return removed;
}

bool DocumentSession::changeAnnotation(int pageIndex, int objectNumber, const QColor &color,
                                       qreal opacity, const QString &contents)
{
    if (!m_document)
        return false;

    const bool changed =
        annotations::update(*m_document, pageIndex, objectNumber, color, opacity, contents);
    if (changed) {
        invalidatePage(pageIndex);
        Q_EMIT annotationsChanged(pageIndex);
    }
    return changed;
}

bool DocumentSession::applyDocumentInfo(const DocumentInfo &info)
{
    if (!m_document || !m_document->isPdf())
        return false;
    m_document->setInfo(info);
    Q_EMIT documentChanged();
    return true;
}

bool DocumentSession::applyAnnotationRect(int pageIndex, int objectNumber, const QRectF &rect)
{
    if (!m_document)
        return false;
    const bool changed = annotations::setRect(*m_document, pageIndex, objectNumber, rect);
    if (changed) {
        invalidatePage(pageIndex);
        Q_EMIT annotationsChanged(pageIndex);
    }
    return changed;
}

bool DocumentSession::setAnnotationRect(int pageIndex, int objectNumber, const QRectF &rect)
{
    if (!m_document || !m_document->isPdf() || objectNumber == 0 || rect.isEmpty())
        return false;

    QRectF before;
    for (const Annotation &annotation : annotationsOnPage(pageIndex)) {
        if (annotation.objectNumber == objectNumber) {
            before = annotation.rect;
            break;
        }
    }
    if (before.isNull() || before == rect)
        return false;

    m_undoStack->push(new MoveAnnotationCommand(this, pageIndex, objectNumber, before, rect,
                                                tr("Move annotation")));
    return true;
}

// --- Pictures, signatures and links ----------------------------------------

bool DocumentSession::addImage(int pageIndex, const QImage &image, const QRectF &rect,
                               const QString &commandText, QString *errorMessage)
{
    if (!m_document || !m_document->isPdf() || image.isNull() || rect.isEmpty()) {
        if (errorMessage)
            *errorMessage = tr("Could not place the image on the page.");
        return false;
    }

    // A picture is a stamp annotation, but its pixels are not something an
    // AnnotationSpec can carry, so undo goes through a document snapshot.
    const QString text = commandText.isEmpty() ? tr("Add image") : commandText;
    return applyStructuralEdit(
        text,
        [&](PdfDocument &document) {
            if (content::addImage(document, pageIndex, image, rect) == 0)
                throw MuError(tr("Could not place the image on the page."));
        },
        errorMessage);
}

bool DocumentSession::addLink(int pageIndex, const QRectF &rect, const QString &uri)
{
    if (!m_document || !m_document->isPdf() || rect.isEmpty() || uri.isEmpty())
        return false;

    QString error;
    return applyStructuralEdit(
        tr("Add link"),
        [&](PdfDocument &document) {
            if (!content::addLink(document, pageIndex, rect, uri))
                throw MuError(tr("That link could not be added."));
        },
        &error);
}

bool DocumentSession::removeLinkAt(int pageIndex, const QPointF &at)
{
    if (!m_document || !m_document->isPdf())
        return false;

    QString error;
    return applyStructuralEdit(
        tr("Remove link"),
        [&](PdfDocument &document) {
            if (!content::removeLinkAt(document, pageIndex, at))
                throw MuError(tr("There is no link there."));
        },
        &error);
}

bool DocumentSession::addFormField(int pageIndex, forms::NewFieldKind kind, const QString &name,
                                   const QRectF &rect, const QStringList &choices)
{
    if (!m_document || !m_document->isPdf())
        return false;

    QString error;
    const bool added = applyStructuralEdit(
        tr("Add form field"),
        [&](PdfDocument &document) {
            if (!forms::createField(document, pageIndex, kind, name, rect, choices))
                throw MuError(tr("That form field could not be added."));
        },
        &error);
    if (added)
        Q_EMIT formsChanged(pageIndex);
    return added;
}

bool DocumentSession::cropPage(int pageIndex, qreal left, qreal top, qreal right, qreal bottom,
                               QString *errorMessage)
{
    if (!m_document || !m_document->isPdf())
        return false;

    return applyStructuralEdit(
        tr("Crop page"),
        [=](PdfDocument &document) { document.cropPage(pageIndex, left, top, right, bottom); },
        errorMessage);
}

// --- Forms -----------------------------------------------------------------

bool DocumentSession::setFormValue(int pageIndex, int objectNumber, const QString &value)
{
    if (!m_document || !m_document->isPdf() || objectNumber == 0)
        return false;

    // The old value is read back from the document so undo restores exactly what
    // was there, including a value the panel never showed.
    QString previous;
    bool exists = false;
    const QList<FormField> fields = forms::onPage(*m_document, pageIndex);
    for (const FormField &field : fields) {
        if (field.objectNumber == objectNumber) {
            previous = field.value;
            exists = true;
            break;
        }
    }
    if (!exists || previous == value)
        return false;

    m_undoStack->push(new SetFormValueCommand(this, pageIndex, objectNumber, previous, value,
                                             tr("Fill in form field"), m_mergeGeneration));
    return true;
}

bool DocumentSession::writeFormValue(int pageIndex, int objectNumber, const QString &value)
{
    if (!m_document)
        return false;

    const bool written = forms::setValue(*m_document, pageIndex, objectNumber, value);
    if (written) {
        invalidatePage(pageIndex);
        Q_EMIT formsChanged(pageIndex);
    }
    return written;
}

namespace {

/// The field a property edit targets, read back from the document so undo
/// restores exactly what was there. False when there is no such widget.
bool findFormField(const PdfDocument &document, int pageIndex, int objectNumber,
                   FormField *found)
{
    for (const FormField &field : forms::onPage(document, pageIndex)) {
        if (field.objectNumber == objectNumber) {
            *found = field;
            return true;
        }
    }
    return false;
}

} // namespace

bool DocumentSession::setFormMaxLength(int pageIndex, int objectNumber, int maxLength)
{
    if (!m_document || !m_document->isPdf() || objectNumber == 0 || maxLength < 0)
        return false;
    FormField field;
    // MaxLen is a text-field entry; writing it on a choice or button field
    // would store a property no reader honours.
    if (!findFormField(*m_document, pageIndex, objectNumber, &field)
        || field.type != FieldType::Text || field.maxLength == maxLength)
        return false;
    m_undoStack->push(new SetFormPropertyCommand(
        this, pageIndex, objectNumber, FormProperty::MaxLength, field.maxLength, maxLength,
        tr("Change field length limit"), m_mergeGeneration));
    return true;
}

bool DocumentSession::setFormRequired(int pageIndex, int objectNumber, bool required)
{
    if (!m_document || !m_document->isPdf() || objectNumber == 0)
        return false;
    FormField field;
    if (!findFormField(*m_document, pageIndex, objectNumber, &field)
        || field.required == required)
        return false;
    m_undoStack->push(new SetFormPropertyCommand(
        this, pageIndex, objectNumber, FormProperty::Required, field.required ? 1 : 0,
        required ? 1 : 0, required ? tr("Require form field") : tr("Make form field optional"),
        m_mergeGeneration));
    return true;
}

bool DocumentSession::setFormReadOnly(int pageIndex, int objectNumber, bool readOnly)
{
    if (!m_document || !m_document->isPdf() || objectNumber == 0)
        return false;
    FormField field;
    if (!findFormField(*m_document, pageIndex, objectNumber, &field)
        || field.readOnly == readOnly)
        return false;
    m_undoStack->push(new SetFormPropertyCommand(
        this, pageIndex, objectNumber, FormProperty::ReadOnly, field.readOnly ? 1 : 0,
        readOnly ? 1 : 0, readOnly ? tr("Make form field read-only")
                                    : tr("Make form field editable"),
        m_mergeGeneration));
    return true;
}

bool DocumentSession::setFormEditableCombo(int pageIndex, int objectNumber, bool editable)
{
    if (!m_document || !m_document->isPdf() || objectNumber == 0)
        return false;
    FormField field;
    if (!findFormField(*m_document, pageIndex, objectNumber, &field)
        || field.type != FieldType::ComboBox || field.editableCombo == editable)
        return false;
    m_undoStack->push(new SetFormPropertyCommand(
        this, pageIndex, objectNumber, FormProperty::EditableCombo,
        field.editableCombo ? 1 : 0, editable ? 1 : 0,
        editable ? tr("Allow typed combo values") : tr("Restrict combo to its options"),
        m_mergeGeneration));
    return true;
}

bool DocumentSession::setFormMultiSelect(int pageIndex, int objectNumber, bool multiSelect)
{
    if (!m_document || !m_document->isPdf() || objectNumber == 0)
        return false;
    FormField field;
    if (!findFormField(*m_document, pageIndex, objectNumber, &field)
        || field.type != FieldType::ListBox || field.multiSelect == multiSelect)
        return false;
    m_undoStack->push(new SetFormPropertyCommand(
        this, pageIndex, objectNumber, FormProperty::MultiSelect,
        field.multiSelect ? 1 : 0, multiSelect ? 1 : 0,
        multiSelect ? tr("Allow several list choices") : tr("Allow one list choice"),
        m_mergeGeneration));
    return true;
}

bool DocumentSession::writeFormMaxLength(int pageIndex, int objectNumber, int maxLength)
{
    if (!m_document)
        return false;
    const bool written = forms::setMaxLength(*m_document, pageIndex, objectNumber, maxLength);
    if (written) {
        invalidatePage(pageIndex);
        Q_EMIT formsChanged(pageIndex);
    }
    return written;
}

bool DocumentSession::writeFormRequired(int pageIndex, int objectNumber, bool required)
{
    if (!m_document)
        return false;
    const bool written = forms::setRequired(*m_document, pageIndex, objectNumber, required);
    if (written) {
        invalidatePage(pageIndex);
        Q_EMIT formsChanged(pageIndex);
    }
    return written;
}

bool DocumentSession::writeFormReadOnly(int pageIndex, int objectNumber, bool readOnly)
{
    if (!m_document)
        return false;
    const bool written = forms::setReadOnly(*m_document, pageIndex, objectNumber, readOnly);
    if (written) {
        invalidatePage(pageIndex);
        Q_EMIT formsChanged(pageIndex);
    }
    return written;
}

bool DocumentSession::writeFormEditableCombo(int pageIndex, int objectNumber, bool editable)
{
    if (!m_document)
        return false;
    const bool written = forms::setEditableCombo(*m_document, pageIndex, objectNumber, editable);
    if (written) {
        invalidatePage(pageIndex);
        Q_EMIT formsChanged(pageIndex);
    }
    return written;
}

bool DocumentSession::writeFormMultiSelect(int pageIndex, int objectNumber, bool multiSelect)
{
    if (!m_document)
        return false;
    const bool written = forms::setMultiSelect(*m_document, pageIndex, objectNumber, multiSelect);
    if (written) {
        invalidatePage(pageIndex);
        Q_EMIT formsChanged(pageIndex);
    }
    return written;
}

// --- Structural edits ------------------------------------------------------

bool DocumentSession::applyStructuralEdit(const QString &commandText,
                                          const std::function<void(PdfDocument &)> &edit,
                                          QString *errorMessage)
{
    if (!m_document || !m_document->isPdf()) {
        if (errorMessage)
            *errorMessage = tr("This file format can be viewed but not edited.");
        return false;
    }

    // Reproducible snapshots: a no-op edit then serialises to the same
    // bytes and can be recognised instead of pushing a phantom undo step.
    SaveOptions snapshot;
    snapshot.reproducible = true;

    QByteArray before;
    QByteArray after;
    try {
        before = m_document->toBytes(snapshot);
        edit(*m_document);
        after = m_document->toBytes(snapshot);
    } catch (const std::exception &failure) {
        if (errorMessage) {
            const auto *muFailure = dynamic_cast<const MuError *>(&failure);
            *errorMessage = muFailure ? muFailure->details()
                                      : QString::fromUtf8(failure.what());
        }
        // The in-place edit may have half-applied, so go back to known-good
        // bytes. A successful rollback is not a modification.
        if (!before.isEmpty() && !restoreDocumentBytes(before)) {
            m_dirtyOutsideStack = true;
            refreshModified();
            if (errorMessage)
                *errorMessage += tr(" The document could not be restored; save a copy now.");
        }
        return false;
    }

    if (before == after)
        return false; // Nothing changed: no undo step, no modified flag.

    if (!restoreDocumentBytes(after)) {
        if (restoreDocumentBytes(before)) {
            if (errorMessage)
                *errorMessage = tr("The edit could not be applied and was rolled back.");
        } else {
            m_dirtyOutsideStack = true;
            refreshModified();
            if (errorMessage)
                *errorMessage = tr("The edit failed and the document could not be restored; "
                                   "save a copy now.");
        }
        return false;
    }

    m_undoStack->push(new StructuralEditCommand(this, std::move(before), std::move(after),
                                                commandText));
    refreshModified();
    return true;
}

bool DocumentSession::restoreDocumentBytes(const QByteArray &bytes)
{
    if (bytes.isEmpty())
        return false;

    try {
        // Snapshots of an encrypted document are encrypted too; without the
        // password the re-open used to fail silently and leave the session
        // pointing at the pre-undo document while the stack moved on.
        auto reopened = PdfDocument::openFromBytes(bytes, m_filePath, m_loadPassword);
        adoptDocument(std::move(reopened), m_filePath, false, true);
    } catch (const std::exception &failure) {
        qCWarning(lcPdf) << "Could not re-open the document after an edit:" << failure.what();
        return false;
    }

    invalidatePage(-1);
    refreshModified();
    return true;
}

QString DocumentSession::filePath() const
{
    return m_filePath;
}

QString DocumentSession::displayName() const
{
    if (m_filePath.isEmpty())
        return tr("Untitled");
    return QFileInfo(m_filePath).fileName();
}

int DocumentSession::pageCount() const
{
    return m_document ? m_document->pageCount() : 0;
}

void DocumentSession::setCurrentPage(int pageIndex)
{
    const int clamped = qBound(0, pageIndex, qMax(0, pageCount() - 1));
    if (clamped == m_currentPage)
        return;
    m_currentPage = clamped;
    Q_EMIT currentPageChanged(m_currentPage);
}

void DocumentSession::setZoom(qreal zoom)
{
    if (!std::isfinite(zoom))
        return;
    const qreal clamped = qBound(minZoom, zoom, maxZoom);
    if (qFuzzyCompare(clamped, m_zoom))
        return;
    m_zoom = clamped;
    Q_EMIT zoomChanged(m_zoom);
}

void DocumentSession::setZoomMode(ZoomMode mode)
{
    if (mode == m_zoomMode)
        return;
    m_zoomMode = mode;
    Q_EMIT zoomModeChanged(m_zoomMode);
}

void DocumentSession::setRotation(int degrees)
{
    const int normalised = ((degrees % 360) + 360) % 360;
    if (normalised == m_rotation)
        return;
    m_rotation = normalised;
    m_renderQueue->discardQueued();
    m_renderQueue->cache().clear();
    Q_EMIT rotationChanged(m_rotation);
}

void DocumentSession::rotateBy(int degrees)
{
    setRotation(m_rotation + degrees);
}

void DocumentSession::setTool(Tool tool)
{
    if (tool == m_tool)
        return;
    m_tool = tool;
    Q_EMIT toolChanged(m_tool);
}

void DocumentSession::setLayout(PageLayout layout)
{
    if (layout == m_layout)
        return;
    m_layout = layout;
    Q_EMIT layoutChanged(m_layout);
}

void DocumentSession::publishStructureNotice()
{
    if (m_structureNotified || !m_document)
        return;

    QString message;
    if (m_document->structureRepaired()) {
        message = tr("MuPDF repaired this PDF's structure. Check the pages, then save if "
                     "they look right.");
    } else if (!m_document->structureWarning().isEmpty()) {
        message = tr("Could not check this PDF's structure: %1")
                      .arg(m_document->structureWarning());
    } else {
        return;
    }

    m_structureNotified = true;
    Q_EMIT userNotice(message);
}

void DocumentSession::setModified(bool modified)
{
    // Kept for callers outside the undo system. It can only add or clear
    // dirtiness the stack does not know about; it cannot declare a document
    // with unsaved undo steps clean.
    m_dirtyOutsideStack = modified;
    refreshModified();
}

bool DocumentSession::setLayerEnabled(int index, bool enabled)
{
    if (!m_document || !m_document->isPdf())
        return false;
    const bool changed = applyStructuralEdit(
        tr("Toggle layer"),
        [=](PdfDocument &document) {
            if (!document.setLayerEnabled(index, enabled))
                throw MuError(tr("That layer cannot be changed."));
        },
        nullptr);
    if (changed)
        invalidatePage(-1);
    return changed;
}

bool DocumentSession::selectLayerConfig(int index)
{
    if (!m_document || !m_document->isPdf())
        return false;
    const bool changed = applyStructuralEdit(
        tr("Layer configuration"),
        [=](PdfDocument &document) {
            if (!document.selectLayerConfig(index))
                throw MuError(tr("That layer configuration cannot be applied."));
        },
        nullptr);
    if (changed)
        invalidatePage(-1);
    return changed;
}

bool DocumentSession::addBookmark(const QString &title, int pageIndex)
{
    if (!m_document || !m_document->isPdf())
        return false;
    const bool changed = applyStructuralEdit(
        tr("Add bookmark"),
        [=](PdfDocument &document) {
            if (!document.addBookmark(title, pageIndex))
                throw MuError(tr("That bookmark could not be added."));
        },
        nullptr);
    if (changed)
        Q_EMIT outlineChanged();
    return changed;
}

bool DocumentSession::addChildBookmark(const QList<int> &parentPath, const QString &title,
                                       int pageIndex)
{
    if (!m_document || !m_document->isPdf())
        return false;
    const bool changed = applyStructuralEdit(
        tr("Add bookmark"),
        [=](PdfDocument &document) {
            if (!document.addChildBookmark(parentPath, title, pageIndex))
                throw MuError(tr("That bookmark could not be added."));
        },
        nullptr);
    if (changed)
        Q_EMIT outlineChanged();
    return changed;
}

bool DocumentSession::renameBookmark(const QList<int> &path, const QString &title)
{
    if (!m_document || !m_document->isPdf())
        return false;
    const bool changed = applyStructuralEdit(
        tr("Rename bookmark"),
        [=](PdfDocument &document) {
            if (!document.renameBookmark(path, title))
                throw MuError(tr("That bookmark could not be renamed."));
        },
        nullptr);
    if (changed)
        Q_EMIT outlineChanged();
    return changed;
}

bool DocumentSession::removeBookmark(const QList<int> &path)
{
    if (!m_document || !m_document->isPdf())
        return false;
    const bool changed = applyStructuralEdit(
        tr("Remove bookmark"),
        [=](PdfDocument &document) {
            if (!document.removeBookmark(path))
                throw MuError(tr("That bookmark could not be removed."));
        },
        nullptr);
    if (changed)
        Q_EMIT outlineChanged();
    return changed;
}

bool DocumentSession::moveBookmark(const QList<int> &path, int delta)
{
    if (!m_document || !m_document->isPdf())
        return false;
    const bool moved = applyStructuralEdit(
        tr("Move bookmark"),
        [=](PdfDocument &document) {
            if (!document.moveBookmark(path, delta))
                throw MuError(tr("That bookmark cannot move any further."));
        },
        nullptr);
    if (moved)
        Q_EMIT outlineChanged();
    return moved;
}

bool DocumentSession::addEmbeddedFile(const QString &name, const QByteArray &data,
                                      const QString &mimeType)
{
    if (!m_document || !m_document->isPdf())
        return false;
    return applyStructuralEdit(
        tr("Attach file"),
        [=](PdfDocument &document) {
            if (!document.addEmbeddedFile(name, data, mimeType))
                throw MuError(tr("Could not attach %1.").arg(name));
        },
        nullptr);
}

bool DocumentSession::removeEmbeddedFile(const QString &name)
{
    if (!m_document || !m_document->isPdf())
        return false;
    return applyStructuralEdit(
        tr("Remove attachment"),
        [=](PdfDocument &document) {
            if (!document.removeEmbeddedFile(name))
                throw MuError(tr("There is no attachment called %1.").arg(name));
        },
        nullptr);
}

bool DocumentSession::renameEmbeddedFile(const QString &oldName, const QString &newName)
{
    if (!m_document || !m_document->isPdf())
        return false;
    return applyStructuralEdit(
        tr("Rename attachment"),
        [=](PdfDocument &document) {
            if (!document.renameEmbeddedFile(oldName, newName))
                throw MuError(tr("That attachment could not be renamed."));
        },
        nullptr);
}

bool DocumentSession::importOutline(const QString &text)
{
    if (!m_document || !m_document->isPdf())
        return false;
    const bool changed = applyStructuralEdit(
        tr("Import bookmarks"),
        [=](PdfDocument &document) {
            if (!document.importOutline(text))
                throw MuError(tr("That bookmark list could not be read."));
        },
        nullptr);
    if (changed)
        Q_EMIT outlineChanged();
    return changed;
}

bool DocumentSession::setLayerLocked(int index, bool locked)
{
    if (!m_document || !m_document->isPdf())
        return false;
    return applyStructuralEdit(
        locked ? tr("Lock layer") : tr("Unlock layer"),
        [=](PdfDocument &document) {
            if (!document.setLayerLocked(index, locked))
                throw MuError(tr("That layer could not be locked or unlocked."));
        },
        nullptr);
}

bool DocumentSession::addLayer(const QString &name, QString *errorMessage)
{
    if (!m_document || !m_document->isPdf()) {
        if (errorMessage)
            *errorMessage = tr("This file format can be viewed but not edited.");
        return false;
    }
    if (name.trimmed().isEmpty()) {
        if (errorMessage)
            *errorMessage = tr("Give the layer a name first.");
        return false;
    }
    // Structural, not a plain command: MuPDF caches the layer list, so the
    // new group only shows up in layers() once the document is re-opened,
    // which applyStructuralEdit already does for its snapshot undo.
    return applyStructuralEdit(
        tr("Add layer"),
        [=](PdfDocument &document) {
            if (document.addLayer(name.trimmed()) < 0)
                throw MuError(tr("That layer could not be added."));
        },
        errorMessage);
}

int DocumentSession::removeAllAnnotations(bool includeLinks)
{
    if (!m_document || !m_document->isPdf())
        return 0;
    int removed = 0;
    const bool changed = applyStructuralEdit(
        tr("Remove all annotations"),
        [&](PdfDocument &document) {
            removed = annotations::removeAll(document, includeLinks);
            if (includeLinks)
                removed += content::removeAllLinks(document);
            if (removed == 0)
                throw MuError(tr("There are no annotations to remove."));
        },
        nullptr);
    if (changed)
        Q_EMIT annotationsChanged(-1);
    return changed ? removed : 0;
}

bool DocumentSession::reversePages()
{
    if (!m_document || !m_document->isPdf() || pageCount() < 2)
        return false;
    return applyStructuralEdit(tr("Reverse pages"),
                               [](PdfDocument &document) { document.reversePages(); }, nullptr);
}

bool DocumentSession::setPageLabels(int fromPage, PdfDocument::PageLabelStyle style,
                                    const QString &prefix, int start)
{
    if (!m_document || !m_document->isPdf())
        return false;
    return applyStructuralEdit(
        tr("Page labels"),
        [=](PdfDocument &document) { document.setPageLabels(fromPage, style, prefix, start); },
        nullptr);
}

int DocumentSession::markMatchingRedactions(const QString &needle, bool matchCase, bool wholeWords,
                                            bool regularExpression, QString *errorMessage)
{
    if (!m_document || !m_document->isPdf() || needle.isEmpty())
        return 0;
    int marked = 0;
    const bool ok = applyStructuralEdit(
        tr("Mark redactions"),
        [&](PdfDocument &document) {
            marked = document.markMatchingRedactions(needle, matchCase, wholeWords,
                                                     regularExpression);
            if (marked == 0)
                throw MuError(tr("No matches for “%1”.").arg(needle));
        },
        errorMessage);
    if (ok)
        Q_EMIT annotationsChanged(-1);
    return ok ? marked : 0;
}

void DocumentSession::invalidatePage(int pageIndex)
{
    if (m_document)
        m_document->discardPageCaches(pageIndex);

    if (pageIndex < 0) {
        m_renderQueue->invalidateContent();
        m_renderQueue->cache().clear();
    } else {
        m_renderQueue->invalidatePage(pageIndex);
        m_renderQueue->cache().invalidatePage(pageIndex);
    }
    Q_EMIT pageInvalidated(pageIndex);
}

} // namespace sweet::core
