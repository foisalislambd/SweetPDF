#pragma once

#include "core/pdf/PdfDocument.h"
#include "core/render/RenderKey.h"
#include "core/render/RenderQueue.h"

#include <QDialog>

#include <memory>
#include <optional>

class QLabel;
class QPushButton;
class QSpinBox;

namespace sweet::ui {

/// Shows one page of the open document beside the same page of another file.
class CompareDialog : public QDialog
{
    Q_OBJECT

public:
    CompareDialog(const std::shared_ptr<sweet::core::PdfDocument> &left, QWidget *parent = nullptr);
    ~CompareDialog() override;

private:
    void chooseOther();
    void render();
    void showPage(bool leftSide, int index, int width);

    std::shared_ptr<sweet::core::PdfDocument> m_left;
    std::shared_ptr<sweet::core::PdfDocument> m_right;
    // Each side rasterises on the shared worker pool through its own queue,
    // so flipping pages never blocks the dialog on a render.
    std::unique_ptr<sweet::core::RenderQueue> m_leftQueue;
    std::unique_ptr<sweet::core::RenderQueue> m_rightQueue;
    std::optional<sweet::core::RenderKey> m_leftKey;
    std::optional<sweet::core::RenderKey> m_rightKey;
    QSpinBox *m_page = nullptr;
    QPushButton *m_previous = nullptr;
    QPushButton *m_next = nullptr;
    QLabel *m_leftName = nullptr;
    QLabel *m_rightName = nullptr;
    QLabel *m_leftView = nullptr;
    QLabel *m_rightView = nullptr;
    QLabel *m_status = nullptr;
};

} // namespace sweet::ui
