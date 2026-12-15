#include "ui/panels/CommentsPanel.h"

#include "core/pdf/PdfExport.h"
#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QTextStream>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QHash>
#include <QListWidget>
#include <QMenu>
#include <QSet>
#include <QShortcut>
#include <QStackedLayout>
#include <QTimer>
#include <QVBoxLayout>

#include <functional>

namespace sweet::ui {
namespace {

constexpr int pageRole = Qt::UserRole + 1;
constexpr int objectRole = Qt::UserRole + 2;
constexpr int resolvedRole = Qt::UserRole + 3;

/// A one-line preview: the note text if there is any, otherwise what kind of
/// markup it is, so a bare highlight still reads as something.
QString previewFor(const core::Annotation &annotation)
{
    QString text = annotation.contents.simplified();
    if (text.isEmpty())
        return core::annotations::displayName(annotation.type);
    if (text.size() > 120)
        text = text.left(117) + QStringLiteral("…");
    return text;
}

QString iconNameFor(core::AnnotationType type)
{
    switch (type) {
    case core::AnnotationType::Highlight:
        return QStringLiteral("highlight");
    case core::AnnotationType::Underline:
        return QStringLiteral("underline");
    case core::AnnotationType::StrikeOut:
        return QStringLiteral("strikeout");
    case core::AnnotationType::Squiggly:
        return QStringLiteral("squiggly");
    case core::AnnotationType::Ink:
        return QStringLiteral("draw");
    case core::AnnotationType::FreeText:
        return QStringLiteral("add-text");
    case core::AnnotationType::Square:
        return QStringLiteral("shape");
    case core::AnnotationType::Circle:
        return QStringLiteral("ellipse");
    case core::AnnotationType::Line:
        return QStringLiteral("line");
    case core::AnnotationType::Redact:
        return QStringLiteral("redact");
    case core::AnnotationType::Stamp:
        return QStringLiteral("stamp");
    case core::AnnotationType::Polygon:
        return QStringLiteral("polygon");
    case core::AnnotationType::PolyLine:
        return QStringLiteral("polyline");
    default:
        return QStringLiteral("comment");
    }
}

} // namespace

CommentsPanel::CommentsPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *stack = new QStackedLayout(this);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->setStackingMode(QStackedLayout::StackOne);

    auto *listPage = new QWidget(this);
    auto *listLayout = new QVBoxLayout(listPage);
    listLayout->setContentsMargins(0, 0, 0, 0);
    listLayout->setSpacing(0);
    m_summary = new QLabel(listPage);
    m_summary->setObjectName(QStringLiteral("SectionLabel"));
    m_summary->setContentsMargins(12, 8, 12, 4);
    listLayout->addWidget(m_summary);
    m_filter = new QLineEdit(listPage);
    m_filter->setPlaceholderText(tr("Filter comments…"));
    m_filter->setClearButtonEnabled(true);
    m_filter->setAccessibleName(tr("Filter comments"));
    listLayout->addWidget(m_filter);
    connect(m_filter, &QLineEdit::textChanged, this, [this](const QString &text) {
        int shown = 0;
        for (int row = 0; row < m_list->count(); ++row) {
            QListWidgetItem *item = m_list->item(row);
            const bool match = text.isEmpty()
                || item->text().contains(text, Qt::CaseInsensitive)
                || item->toolTip().contains(text, Qt::CaseInsensitive);
            item->setHidden(!match);
            shown += match ? 1 : 0;
        }
        m_summary->setText(tr("%1 of %n comment(s)", nullptr, m_list->count()).arg(shown));
    });

    m_list = new QListWidget(listPage);
    m_list->setObjectName(QStringLiteral("CommentList"));
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setSelectionMode(QAbstractItemView::SingleSelection);
    m_list->setWordWrap(true);
    m_list->setIconSize(QSize(16, 16));
    m_list->setUniformItemSizes(false);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    m_list->setAccessibleName(tr("Comments"));
    listLayout->addWidget(m_list, 1);

    auto *actions = new QHBoxLayout;
    actions->setContentsMargins(8, 4, 8, 8);
    m_exportSummary = new QPushButton(tr("Export summary…"), listPage);
    m_exportSummary->setIcon(icon(QStringLiteral("export")));
    m_exportSummary->setAccessibleName(tr("Export comment summary"));
    m_exportSummary->setToolTip(tr("Save every comment as a readable text summary."));
    connect(m_exportSummary, &QPushButton::clicked, this, [this] {
        if (!m_session || !m_session->isLoaded())
            return;
        const QString summary = core::exporter::annotationSummary(*m_session->document());
        if (summary.isEmpty()) {
            Q_EMIT statusMessage(tr("There are no comments to export."));
            return;
        }
        QString suggested = QFileInfo(m_session->document()->filePath()).completeBaseName();
        if (suggested.isEmpty())
            suggested = tr("comments");
        suggested += QStringLiteral("-comments.txt");
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Export comment summary"), suggested, tr("Text files (*.txt)"));
        if (path.isEmpty())
            return;
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            Q_EMIT statusMessage(tr("Could not write %1.").arg(QFileInfo(path).fileName()));
            return;
        }
        QTextStream stream(&file);
        stream.setEncoding(QStringConverter::Utf8);
        stream << summary;
        stream.flush();
        if (!file.commit()) {
            Q_EMIT statusMessage(tr("Could not write %1.").arg(QFileInfo(path).fileName()));
            return;
        }
        Q_EMIT statusMessage(tr("Comment summary saved to %1.").arg(QFileInfo(path).fileName()));
    });
    actions->addWidget(m_exportSummary);

    m_resolve = new QPushButton(tr("Resolve"), listPage);
    m_resolve->setIcon(icon(QStringLiteral("check")));
    m_resolve->setEnabled(false);
    m_resolve->setAccessibleName(tr("Resolve or reopen selected comment"));
    m_resolve->setToolTip(tr("Mark the selected comment resolved, or reopen it. "
                             "This can be undone."));
    connect(m_resolve, &QPushButton::clicked, this, &CommentsPanel::toggleResolvedSelected);
    actions->addWidget(m_resolve);

    m_removeAll = new QPushButton(tr("Remove all"), listPage);
    m_removeAll->setIcon(icon(QStringLiteral("remove-all")));
    m_removeAll->setAccessibleName(tr("Remove all comments"));
    m_removeAll->setToolTip(tr("Remove every markup annotation. Links and form fields stay. "
                               "This can be undone."));
    connect(m_removeAll, &QPushButton::clicked, this, [this] {
        if (!m_session || m_list->count() == 0)
            return;
        const auto answer = QMessageBox::question(
            this, tr("Remove all comments"),
            tr("Remove all %n comment(s) and markup from this PDF? Links and form fields "
               "stay. You can undo this.",
               nullptr, m_list->count()),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes)
            return;
        const int removed = m_session->removeAllAnnotations(false);
        Q_EMIT statusMessage(removed > 0 ? tr("Removed %n comment(s).", nullptr, removed)
                                         : tr("Nothing was removed."));
    });
    actions->addWidget(m_removeAll);
    listLayout->addLayout(actions);
    stack->addWidget(listPage);
    auto *deleteShortcut = new QShortcut(QKeySequence::Delete, m_list);
    deleteShortcut->setContext(Qt::WidgetShortcut);
    connect(deleteShortcut, &QShortcut::activated, this, &CommentsPanel::deleteSelected);

    m_emptyState = new QWidget(this);
    auto *emptyLayout = new QVBoxLayout(m_emptyState);
    emptyLayout->setContentsMargins(22, 32, 22, 22);
    emptyLayout->setSpacing(10);
    emptyLayout->addStretch(1);

    m_glyph = new QLabel(m_emptyState);
    m_glyph->setAlignment(Qt::AlignCenter);
    const auto retint = [this] {
        m_glyph->setPixmap(Theme::instance()
                               .icon(QStringLiteral("comment"),
                                     Theme::instance().palette().textMuted)
                               .pixmap(32, 32));
    };
    retint();
    connect(&Theme::instance(), &Theme::changed, this, retint);
    emptyLayout->addWidget(m_glyph);

    auto *heading = new QLabel(tr("No comments yet"), m_emptyState);
    heading->setObjectName(QStringLiteral("PanelTitle"));
    heading->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(heading);

    auto *hint = new QLabel(tr("Highlight text, draw, or drop a note on the page and it will "
                               "show up here."),
                            m_emptyState);
    hint->setObjectName(QStringLiteral("SectionLabel"));
    hint->setAlignment(Qt::AlignCenter);
    hint->setWordWrap(true);
    emptyLayout->addWidget(hint);
    emptyLayout->addStretch(2);
    stack->addWidget(m_emptyState);

    m_rebuildTimer = new QTimer(this);
    m_rebuildTimer->setSingleShot(true);
    m_rebuildTimer->setInterval(60);
    connect(m_rebuildTimer, &QTimer::timeout, this, &CommentsPanel::rebuild);

    connect(m_list, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
        Q_EMIT annotationActivated(item->data(pageRole).toInt(), item->data(objectRole).toInt());
    });
    connect(m_list, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        Q_EMIT annotationActivated(item->data(pageRole).toInt(), item->data(objectRole).toInt());
    });
    connect(m_list, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem *, QListWidgetItem *) { refreshResolveButton(); });
    connect(m_list, &QListWidget::customContextMenuRequested, this, [this](const QPoint &at) {
        QListWidgetItem *item = m_list->itemAt(at);
        if (!item)
            return;
        m_list->setCurrentItem(item);

        QMenu menu(this);
        const bool resolved = item->data(resolvedRole).toBool();
        menu.addAction(icon(resolved ? QStringLiteral("comment") : QStringLiteral("check")),
                       resolved ? tr("Reopen") : tr("Resolve"), this,
                       &CommentsPanel::toggleResolvedSelected);
        QAction *edit = menu.addAction(icon(QStringLiteral("comment")), tr("Edit note…"), this,
                                       &CommentsPanel::editSelected);
        edit->setShortcut(QKeySequence(Qt::Key_F2));
        QAction *remove = menu.addAction(icon(QStringLiteral("trash")), tr("Delete"), this,
                                         &CommentsPanel::deleteSelected);
        remove->setShortcut(QKeySequence::Delete);

        // Print/hidden are read back from the document, not cached in the
        // list item, so the ticks cannot disagree with the file.
        if (m_session) {
            const int pageIndex = item->data(pageRole).toInt();
            const int objectNumber = item->data(objectRole).toInt();
            for (const core::Annotation &annotation : m_session->annotationsOnPage(pageIndex)) {
                if (annotation.objectNumber != objectNumber || !annotation.editable)
                    continue;
                menu.addSeparator();
                QAction *print = menu.addAction(icon(QStringLiteral("print")), tr("Print"));
                print->setCheckable(true);
                print->setChecked(annotation.print);
                print->setToolTip(tr("Print this annotation with the page"));
                connect(print, &QAction::toggled, this,
                        [this, pageIndex, objectNumber, hidden = annotation.hidden](bool checked) {
                            m_session->setAnnotationFlags(pageIndex, objectNumber, checked,
                                                          hidden);
                        });
                QAction *hidden = menu.addAction(icon(QStringLiteral("eye-off")), tr("Hidden"));
                hidden->setCheckable(true);
                hidden->setChecked(annotation.hidden);
                hidden->setToolTip(tr("Hide this annotation on screen and in print"));
                connect(hidden, &QAction::toggled, this,
                        [this, pageIndex, objectNumber, printFlag = annotation.print](
                            bool checked) {
                            m_session->setAnnotationFlags(pageIndex, objectNumber, printFlag,
                                                          checked);
                        });
                break;
            }
        }
        menu.exec(m_list->viewport()->mapToGlobal(at));
    });

    connect(&Theme::instance(), &Theme::changed, this, &CommentsPanel::scheduleRebuild);

    rebuild();
}

void CommentsPanel::setSession(core::DocumentSession *session)
{
    if (m_session)
        m_session->disconnect(this);

    m_session = session;
    if (m_session) {
        connect(m_session, &core::DocumentSession::annotationsChanged, this,
                &CommentsPanel::scheduleRebuild);
        connect(m_session, &core::DocumentSession::documentChanged, this,
                &CommentsPanel::scheduleRebuild);
        connect(m_session, &core::DocumentSession::selectedAnnotationChanged, this,
                [this](int, int objectNumber) {
                    // Follow the canvas selection without emitting our own.
                    for (int row = 0; row < m_list->count(); ++row) {
                        QListWidgetItem *item = m_list->item(row);
                        if (item->data(objectRole).toInt() != objectNumber)
                            continue;
                        const QSignalBlocker blocker(m_list);
                        m_list->setCurrentItem(item);
                        m_list->scrollToItem(item);
                        return;
                    }
                });
    }
    rebuild();
}

void CommentsPanel::scheduleRebuild()
{
    m_rebuildTimer->start();
}

void CommentsPanel::rebuild()
{
    const int previous = m_list->currentItem()
        ? m_list->currentItem()->data(objectRole).toInt()
        : 0;

    m_list->clear();

    QList<core::Annotation> found;
    if (m_session && m_session->isLoaded() && m_session->document()->isPdf())
        found = core::annotations::all(*m_session->document());

    // Replies hang under the annotation they answer (inReplyTo), so a thread
    // reads top to bottom instead of scattering by page position. A reply
    // whose parent is not shown - deleted, or a form widget - stands alone,
    // and a cycle in a damaged file degrades to plain rows rather than
    // looping or dropping comments.
    QList<core::Annotation> shown;
    QHash<int, int> shownIndex; // object number -> position in `shown`
    for (const core::Annotation &annotation : found) {
        if (!annotation.editable)
            continue;
        shownIndex.insert(annotation.objectNumber, shown.size());
        shown.append(annotation);
    }
    QHash<int, QList<int>> repliesOf; // parent object number -> child positions
    QList<int> roots;
    for (int index = 0; index < shown.size(); ++index) {
        const int parent = shown.at(index).inReplyTo;
        if (parent != 0 && parent != shown.at(index).objectNumber
            && shownIndex.contains(parent))
            repliesOf[parent].append(index);
        else
            roots.append(index);
    }
    QList<QPair<int, int>> ordered; // (position in shown, reply depth)
    QSet<int> placed;
    const std::function<void(int, int)> place = [&](int index, int depth) {
        if (placed.contains(index))
            return;
        placed.insert(index);
        ordered.append({index, depth});
        for (const int child : repliesOf.value(shown.at(index).objectNumber))
            place(child, depth + 1);
    };
    for (const int root : roots)
        place(root, 0);
    for (int index = 0; index < shown.size(); ++index)
        place(index, 0); // Anything left is part of a reply cycle.

    int resolvedCount = 0;
    for (const auto &[index, depth] : ordered) {
        const core::Annotation &annotation = shown.at(index);
        resolvedCount += annotation.resolved ? 1 : 0;

        auto *item = new QListWidgetItem(m_list);
        item->setData(pageRole, annotation.pageIndex);
        item->setData(objectRole, annotation.objectNumber);
        item->setData(resolvedRole, annotation.resolved);

        const QString author = annotation.author.isEmpty() ? tr("You") : annotation.author;
        QString meta = tr("Page %1 · %2").arg(annotation.pageIndex + 1).arg(author);
        if (depth > 0)
            meta = tr("Reply · %1").arg(meta);
        if (annotation.resolved)
            meta += tr(" · Resolved");
        // Indent by depth, capped so a deep thread stays readable in a
        // narrow panel; the "Reply" label carries the meaning for anyone
        // who cannot see the indent.
        const QString indent = QString(qMin(depth, 4) * 3, QLatin1Char(' '));
        item->setText(QStringLiteral("%1%2\n%1%3").arg(indent, previewFor(annotation), meta));
        // Resolved threads recede: muted text and a check instead of the
        // markup glyph, so open comments are what the eye lands on.
        if (annotation.resolved) {
            item->setIcon(Theme::instance().icon(QStringLiteral("check"),
                                                 Theme::instance().palette().textMuted));
            item->setForeground(Theme::instance().palette().textMuted);
        } else {
            // Tinted with the annotation's own colour, so the list reads
            // like the page.
            const QColor tint = annotation.color.isValid()
                ? annotation.color
                : Theme::instance().palette().textMuted;
            item->setIcon(Theme::instance().icon(iconNameFor(annotation.type), tint));
        }
        QString tip = annotation.contents.isEmpty()
            ? core::annotations::displayName(annotation.type)
            : annotation.contents;
        if (annotation.resolved)
            tip += tr("\nResolved");
        else if (!annotation.state.isEmpty())
            tip += tr("\nState: %1").arg(annotation.state);
        if (annotation.hidden)
            tip += tr("\nHidden on screen and in print");
        else if (!annotation.print)
            tip += tr("\nShown on screen, not printed");
        item->setToolTip(tip);
    }

    m_emptyState->setVisible(m_list->count() == 0);
    m_list->parentWidget()->setVisible(m_list->count() > 0);
    QString summary = tr("%n comment(s)", nullptr, m_list->count());
    if (resolvedCount > 0)
        summary += tr(" · %n resolved", nullptr, resolvedCount);
    m_summary->setText(summary);
    m_filter->setVisible(m_list->count() > 6);
    if (!m_filter->text().isEmpty())
        Q_EMIT m_filter->textChanged(m_filter->text());

    if (previous != 0) {
        for (int row = 0; row < m_list->count(); ++row) {
            if (m_list->item(row)->data(objectRole).toInt() == previous) {
                const QSignalBlocker blocker(m_list);
                m_list->setCurrentRow(row);
                break;
            }
        }
    }
    refreshResolveButton();
}

void CommentsPanel::refreshResolveButton()
{
    QListWidgetItem *item = m_list->currentItem();
    m_resolve->setEnabled(item != nullptr);
    const bool resolved = item && item->data(resolvedRole).toBool();
    m_resolve->setText(resolved ? tr("Reopen") : tr("Resolve"));
    m_resolve->setIcon(icon(resolved ? QStringLiteral("comment") : QStringLiteral("check")));
}

void CommentsPanel::toggleResolvedSelected()
{
    QListWidgetItem *item = m_list->currentItem();
    if (!item || !m_session) {
        Q_EMIT statusMessage(tr("Select a comment first."));
        return;
    }
    const int pageIndex = item->data(pageRole).toInt();
    const int objectNumber = item->data(objectRole).toInt();
    // Read the state back from the document rather than trusting the row:
    // the canvas may have resolved it since the list was built.
    for (const core::Annotation &annotation : m_session->annotationsOnPage(pageIndex)) {
        if (annotation.objectNumber != objectNumber)
            continue;
        const bool resolved = !annotation.resolved;
        if (m_session->setAnnotationResolved(pageIndex, objectNumber, resolved))
            Q_EMIT statusMessage(resolved ? tr("Comment resolved.") : tr("Comment reopened."));
        else
            Q_EMIT statusMessage(tr("That comment could not be updated."));
        return;
    }
    Q_EMIT statusMessage(tr("That comment is no longer there."));
}

void CommentsPanel::deleteSelected()
{
    QListWidgetItem *item = m_list->currentItem();
    if (!item || !m_session)
        return;

    const int pageIndex = item->data(pageRole).toInt();
    const int objectNumber = item->data(objectRole).toInt();
    const QList<core::Annotation> found = m_session->annotationsOnPage(pageIndex);
    for (const core::Annotation &annotation : found) {
        if (annotation.objectNumber == objectNumber) {
            m_session->removeAnnotation(annotation);
            return;
        }
    }
}

void CommentsPanel::editSelected()
{
    QListWidgetItem *item = m_list->currentItem();
    if (!item || !m_session)
        return;

    const int pageIndex = item->data(pageRole).toInt();
    const int objectNumber = item->data(objectRole).toInt();
    const QList<core::Annotation> found = m_session->annotationsOnPage(pageIndex);
    for (const core::Annotation &annotation : found) {
        if (annotation.objectNumber != objectNumber)
            continue;

        bool accepted = false;
        const QString text = QInputDialog::getMultiLineText(this, tr("Edit note"), tr("Note text:"),
                                                            annotation.contents, &accepted);
        if (accepted)
            m_session->modifyAnnotation(annotation, annotation.color, annotation.opacity, text);
        return;
    }
}

} // namespace sweet::ui
