#pragma once

#include <QDialog>

class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;

namespace sweet::core {
class DocumentSession;
}

namespace sweet::ui {

/// Lists the document-level JavaScript actions a PDF carries and removes them.
///
/// SweetPDF never runs these scripts; they are shown read-only so the reader
/// can see what would run in another reader, and removal is the only edit
/// offered. Adding scripts is deliberately not offered here.
class JavaScriptDialog : public QDialog
{
    Q_OBJECT

public:
    explicit JavaScriptDialog(sweet::core::DocumentSession *session,
                              QWidget *parent = nullptr);

    /// True when at least one removal was applied (and can be undone).
    bool changed() const noexcept { return m_changed; }

private:
    void refresh();
    void updatePreview();
    void removeSelected();
    void removeAll();

    sweet::core::DocumentSession *m_session = nullptr;
    QListWidget *m_list = nullptr;
    QPlainTextEdit *m_preview = nullptr;
    QLabel *m_status = nullptr;
    QPushButton *m_removeSelected = nullptr;
    QPushButton *m_removeAll = nullptr;
    bool m_changed = false;
};

} // namespace sweet::ui
