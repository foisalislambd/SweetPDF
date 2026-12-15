#pragma once

#include <QList>
#include <QWidget>

class QComboBox;
class QFrame;
class QToolButton;

namespace sweet::ui {

class PageView;

/// Floating bar over the page canvas with the controls needed while reading:
/// pointer mode, zoom and page layout. Keeping them here means they stay within
/// a short mouse travel of the page, instead of at the top of a ribbon.
class ViewerToolbar : public QWidget
{
    Q_OBJECT

public:
    explicit ViewerToolbar(PageView *view);
    ~ViewerToolbar() override { qWarning("DBG ~ViewerToolbar"); }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void reposition();
    void setCompact(bool compact);
    void syncZoomBox(qreal zoom);
    void syncLayoutButton();
    QToolButton *addButton(const QString &iconName, const QString &tooltip, bool checkable);

    PageView *m_view = nullptr;
    QComboBox *m_zoomBox = nullptr;
    QFrame *m_fitDivider = nullptr;
    QToolButton *m_layoutButton = nullptr;
    QList<QToolButton *> m_fitButtons;
    bool m_syncingZoom = false;
    bool m_compact = false;
};

} // namespace sweet::ui
