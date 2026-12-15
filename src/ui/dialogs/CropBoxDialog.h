#pragma once

#include <QDialog>
#include <QRectF>

class QComboBox;
class QDialogButtonBox;
class QDoubleSpinBox;
class QLabel;

namespace sweet::core {
class DocumentSession;
}

namespace sweet::ui {

/// Edits a page's crop box directly, in PDF points, where Crop Page only
/// insets the current box by margins. The box is applied through the
/// session's structural edit, so it is one undo step and a box that falls
/// outside any page's media box changes nothing.
class CropBoxDialog : public QDialog
{
    Q_OBJECT

public:
    CropBoxDialog(sweet::core::DocumentSession *session, int pageIndex,
                  QWidget *parent = nullptr);

    /// True when a new crop box was applied (and can be undone).
    bool changed() const noexcept { return m_changed; }
    bool allPages() const;

private:
    void updateDerived();
    void tryApply();

    sweet::core::DocumentSession *m_session = nullptr;
    int m_pageIndex = 0;
    QRectF m_initialBox;
    QDoubleSpinBox *m_left = nullptr;
    QDoubleSpinBox *m_bottom = nullptr;
    QDoubleSpinBox *m_width = nullptr;
    QDoubleSpinBox *m_height = nullptr;
    QComboBox *m_scope = nullptr;
    QLabel *m_derived = nullptr;
    QLabel *m_status = nullptr;
    QDialogButtonBox *m_buttons = nullptr;
    bool m_changed = false;
};

} // namespace sweet::ui
