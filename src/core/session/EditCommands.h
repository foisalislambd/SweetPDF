#pragma once

#include "core/pdf/PdfAnnotations.h"
#include "core/pdf/PdfDocument.h"

#include <QByteArray>
#include <QUndoCommand>

#include <functional>

namespace sweet::core {

class DocumentSession;

/// Adds one annotation. Undo deletes it again; redo re-creates it from the same
/// specification, which is why the specification, not the created object, is what
/// the command stores.
class AddAnnotationCommand : public QUndoCommand
{
public:
    AddAnnotationCommand(DocumentSession *session, AnnotationSpec spec, const QString &text);

    void redo() override;
    void undo() override;

private:
    DocumentSession *m_session = nullptr;
    AnnotationSpec m_spec;
    int m_objectNumber = 0;
};

/// Deletes one annotation, keeping enough of it to put it back.
class RemoveAnnotationCommand : public QUndoCommand
{
public:
    RemoveAnnotationCommand(DocumentSession *session, const Annotation &annotation);

    void redo() override;
    void undo() override;

private:
    DocumentSession *m_session = nullptr;
    AnnotationSpec m_spec;
    int m_objectNumber = 0;
};

/// Changes the colour, opacity or text of an annotation.
class ModifyAnnotationCommand : public QUndoCommand
{
public:
    ModifyAnnotationCommand(DocumentSession *session, const Annotation &before,
                            const QColor &color, qreal opacity, const QString &contents,
                            const QString &text, int mergeGeneration = 0);

    void redo() override;
    void undo() override;

    int id() const override { return 0x5A11; }
    bool mergeWith(const QUndoCommand *other) override;

private:
    void apply(const QColor &color, qreal opacity, const QString &contents);

    DocumentSession *m_session = nullptr;
    int m_pageIndex = -1;
    int m_objectNumber = 0;
    QColor m_oldColor;
    QColor m_newColor;
    qreal m_oldOpacity = 1.0;
    qreal m_newOpacity = 1.0;
    QString m_oldContents;
    QString m_newContents;
    int m_mergeGeneration = 0; ///< Save-point barrier: never merge across a save.
};

/// Changes an annotation's review state (resolved or not).
class AnnotationStateCommand : public QUndoCommand
{
public:
    AnnotationStateCommand(DocumentSession *session, int pageIndex, int objectNumber,
                           QString oldState, QString newState, const QString &text);

    void redo() override;
    void undo() override;

private:
    DocumentSession *m_session = nullptr;
    int m_pageIndex = -1;
    int m_objectNumber = 0;
    QString m_oldState;
    QString m_newState;
};

/// Changes an annotation's print/hidden flags (/F).
class AnnotationFlagsCommand : public QUndoCommand
{
public:
    AnnotationFlagsCommand(DocumentSession *session, int pageIndex, int objectNumber,
                           bool oldPrint, bool oldHidden, bool newPrint, bool newHidden,
                           const QString &text);

    void redo() override;
    void undo() override;

private:
    DocumentSession *m_session = nullptr;
    int m_pageIndex = -1;
    int m_objectNumber = 0;
    bool m_oldPrint = true;
    bool m_oldHidden = false;
    bool m_newPrint = true;
    bool m_newHidden = false;
};

class MoveAnnotationCommand : public QUndoCommand
{
public:
    MoveAnnotationCommand(DocumentSession *session, int pageIndex, int objectNumber, QRectF before,
                          QRectF after, const QString &text);

    void redo() override;
    void undo() override;

private:
    DocumentSession *m_session = nullptr;
    int m_pageIndex = -1;
    int m_objectNumber = 0;
    QRectF m_before;
    QRectF m_after;
};

/// Rewrites the document description. Consecutive edits of the same file merge.
class SetInfoCommand : public QUndoCommand
{
public:
    SetInfoCommand(DocumentSession *session, DocumentInfo before, DocumentInfo after,
                   const QString &text, int mergeGeneration = 0);

    void redo() override;
    void undo() override;

    int id() const override { return 0x5A13; }
    bool mergeWith(const QUndoCommand *other) override;

private:
    DocumentSession *m_session = nullptr;
    DocumentInfo m_before;
    DocumentInfo m_after;
    int m_mergeGeneration = 0;
};

/// Types a value into a form field. Filling in a form is an edit like any other,
/// so it belongs on the undo stack; consecutive edits of the same field merge so
/// that typing a name is one step rather than one per commit.
class SetFormValueCommand : public QUndoCommand
{
public:
    SetFormValueCommand(DocumentSession *session, int pageIndex, int objectNumber,
                        QString oldValue, QString newValue, const QString &text,
                        int mergeGeneration = 0);

    void redo() override;
    void undo() override;

    int id() const override { return 0x5A12; }
    bool mergeWith(const QUndoCommand *other) override;

private:
    DocumentSession *m_session = nullptr;
    int m_pageIndex = -1;
    int m_objectNumber = 0;
    QString m_oldValue;
    QString m_newValue;
    int m_mergeGeneration = 0;
};

/// Which authoring property of a form field a command rewrites.
enum class FormProperty { MaxLength, Required, ReadOnly, EditableCombo, MultiSelect };

/// Changes one authoring property (length limit, required, read-only) of a
/// form field. The core setters are symmetric - writing the old value back
/// restores the field exactly - so undo needs no document snapshot, unlike a
/// structural edit. Values travel as ints; the flags use 0 and 1. Consecutive
/// edits of the same property merge, so stepping a spin box is one undo step.
class SetFormPropertyCommand : public QUndoCommand
{
public:
    SetFormPropertyCommand(DocumentSession *session, int pageIndex, int objectNumber,
                           FormProperty property, int oldValue, int newValue,
                           const QString &text, int mergeGeneration = 0);

    void redo() override;
    void undo() override;

    int id() const override { return 0x5A14; }
    bool mergeWith(const QUndoCommand *other) override;

private:
    void apply(int value);

    DocumentSession *m_session = nullptr;
    int m_pageIndex = -1;
    int m_objectNumber = 0;
    FormProperty m_property = FormProperty::Required;
    int m_oldValue = 0;
    int m_newValue = 0;
    int m_mergeGeneration = 0; ///< Save-point barrier: never merge across a save.
};

/// Anything that changes the page tree: pages inserted, deleted, reordered,
/// merged in, or redactions burnt into the content.
///
/// These are undone by keeping the serialised document from before and after the
/// edit and re-opening it. Re-opening costs a copy of the file, but it is the
/// only way to guarantee that no cached page, display list or queued render still
/// points at an object that has been removed - and it makes undo exact rather
/// than an attempt to reverse the operation.
class StructuralEditCommand : public QUndoCommand
{
public:
    /// `before` and `after` are complete documents. The edit has already been
    /// applied when this command is constructed, so the first redo() does nothing.
    StructuralEditCommand(DocumentSession *session, QByteArray before, QByteArray after,
                          const QString &text);

    void redo() override;
    void undo() override;

private:
    DocumentSession *m_session = nullptr;
    QByteArray m_before;
    QByteArray m_after;
    bool m_alreadyApplied = true;
};

} // namespace sweet::core
