#pragma once

#include <QWidget>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedLayout;

namespace sweet::core {
class DocumentSession;
}

namespace sweet::ui {

/// Embedded files from the PDF name tree, with a way to save one out.
class AttachmentsPanel : public QWidget
{
    Q_OBJECT

public:
    explicit AttachmentsPanel(QWidget *parent = nullptr);

    void setSession(sweet::core::DocumentSession *session);

Q_SIGNALS:
    void saveRequested(int index);
    void addRequested();
    void statusMessage(const QString &message);

private:
    void rebuild();
    void renameSelected();
    void removeSelected();

    sweet::core::DocumentSession *m_session = nullptr;
    QStackedLayout *m_stack = nullptr;
    QListWidget *m_files = nullptr;
    QLabel *m_summary = nullptr;
    QLineEdit *m_filter = nullptr;
    QPushButton *m_save = nullptr;
    QPushButton *m_rename = nullptr;
    QPushButton *m_remove = nullptr;
    QLabel *m_glyph = nullptr;
};

} // namespace sweet::ui
