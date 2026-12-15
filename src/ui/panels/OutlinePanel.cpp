#include "ui/panels/OutlinePanel.h"

#include "core/pdf/PdfDocument.h"
#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QAction>
#include <QFont>
#include <QSet>
#include <QInputDialog>
#include <QLineEdit>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QShortcut>
#include <QMenu>
#include <QPushButton>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <functional>

namespace sweet::ui {
namespace {

constexpr int pageIndexRole = Qt::UserRole + 1;
constexpr int pathRole = Qt::UserRole + 2;

QWidget *makeEmptyState(const QString &title, const QString &hint, QWidget *parent)
{
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(24, 40, 24, 24);
    layout->setSpacing(6);
    layout->addStretch(1);

    auto *heading = new QLabel(title, page);
    heading->setAlignment(Qt::AlignCenter);
    heading->setObjectName(QStringLiteral("PanelTitle"));
    layout->addWidget(heading);

    auto *body = new QLabel(hint, page);
    body->setAlignment(Qt::AlignCenter);
    body->setWordWrap(true);
    body->setObjectName(QStringLiteral("SectionLabel"));
    layout->addWidget(body);

    layout->addStretch(2);
    return page;
}

} // namespace

OutlinePanel::OutlinePanel(QWidget *parent)
    : QWidget(parent)
{
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *stack = new QStackedWidget(this);
    layout->addWidget(stack);

    auto *treePage = new QWidget(stack);
    auto *treeLayout = new QVBoxLayout(treePage);
    treeLayout->setContentsMargins(0, 0, 0, 0);
    treeLayout->setSpacing(0);
    m_filter = new QLineEdit(treePage);
    m_filter->setPlaceholderText(tr("Filter bookmarks…"));
    m_filter->setClearButtonEnabled(true);
    m_filter->setAccessibleName(tr("Filter bookmarks"));
    treeLayout->addWidget(m_filter);
    auto *expandRow = new QHBoxLayout;
    expandRow->setContentsMargins(8, 2, 8, 2);
    auto *expandAll = new QPushButton(tr("Expand all"), treePage);
    auto *collapseAll = new QPushButton(tr("Collapse all"), treePage);
    expandRow->addWidget(expandAll);
    expandRow->addWidget(collapseAll);
    treeLayout->addLayout(expandRow);

    m_tree = new QTreeWidget(treePage);
    m_tree->setColumnCount(2);
    m_tree->setHeaderHidden(true);
    m_tree->setAccessibleName(tr("Bookmarks"));
    m_tree->setIndentation(14);
    m_tree->setAnimated(true);
    m_tree->setExpandsOnDoubleClick(false);
    m_tree->setUniformRowHeights(true);
    treeLayout->addWidget(m_tree, 1);
    stack->addWidget(treePage);
    connect(expandAll, &QPushButton::clicked, m_tree, &QTreeWidget::expandAll);
    connect(collapseAll, &QPushButton::clicked, m_tree, &QTreeWidget::collapseAll);
    connect(m_filter, &QLineEdit::textChanged, this, [this](const QString &text) {
        const std::function<bool(QTreeWidgetItem *)> apply =
            [this, &text, &apply](QTreeWidgetItem *item) {
                bool childMatches = false;
                for (int index = 0; index < item->childCount(); ++index)
                    childMatches = apply(item->child(index)) || childMatches;
                const bool match = text.isEmpty()
                    || item->text(0).contains(text, Qt::CaseInsensitive) || childMatches;
                item->setHidden(!match);
                if (!text.isEmpty() && childMatches)
                    item->setExpanded(true);
                return match;
            };
        for (int index = 0; index < m_tree->topLevelItemCount(); ++index)
            apply(m_tree->topLevelItem(index));
    });
    auto *renameShortcut = new QShortcut(QKeySequence(Qt::Key_F2), m_tree);
    renameShortcut->setContext(Qt::WidgetShortcut);
    connect(renameShortcut, &QShortcut::activated, this, &OutlinePanel::renameBookmark);
    auto *deleteShortcut = new QShortcut(QKeySequence::Delete, m_tree);
    deleteShortcut->setContext(Qt::WidgetShortcut);
    connect(deleteShortcut, &QShortcut::activated, this, &OutlinePanel::removeBookmark);

    m_emptyState = makeEmptyState(tr("No bookmarks"),
                                  tr("Bookmark the page you are reading. Entries you add are "
                                     "saved with the PDF."),
                                  stack);
    stack->addWidget(m_emptyState);
    stack->setCurrentWidget(m_emptyState);

    m_addButton = new QPushButton(tr("Bookmark this page"), this);
    m_addButton->setIcon(icon(QStringLiteral("bookmark")));
    layout->addWidget(m_addButton);
    connect(m_addButton, &QPushButton::clicked, this, &OutlinePanel::addBookmark);

    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_tree, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &at) {
        QTreeWidgetItem *item = m_tree->itemAt(at);
        if (!item || !m_session || !m_session->isLoaded() || !m_session->document()->isPdf())
            return;
        // Right-click does not change the current row. Use the row under the pointer.
        m_tree->setCurrentItem(item);
        QMenu menu(this);
        QAction *child = menu.addAction(tr("Add sub-bookmark"));
        QAction *up = menu.addAction(tr("Move up"));
        QAction *down = menu.addAction(tr("Move down"));
        QAction *rename = menu.addAction(tr("Rename"));
        QAction *remove = menu.addAction(tr("Delete"));
        QAction *chosen = menu.exec(m_tree->viewport()->mapToGlobal(at));
        if (chosen == child)
            addChildBookmark();
        else if (chosen == up)
            moveBookmark(-1);
        else if (chosen == down)
            moveBookmark(1);
        else if (chosen == rename)
            renameBookmark();
        else if (chosen == remove)
            removeBookmark();
    });

    connect(m_tree, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item, int) {
        if (!m_session)
            return;
        const int pageIndex = item->data(0, pageIndexRole).toInt();
        if (pageIndex >= 0)
            m_session->setCurrentPage(pageIndex);
    });
}

void OutlinePanel::setSession(core::DocumentSession *session)
{
    if (m_session == session)
        return;

    if (m_session)
        m_session->disconnect(this);

    m_session = session;
    if (m_session) {
        connect(m_session, &core::DocumentSession::documentChanged, this,
                &OutlinePanel::rebuild);
        connect(m_session, &core::DocumentSession::outlineChanged, this, &OutlinePanel::rebuild);
    }
    rebuild();
}

QList<int> OutlinePanel::pathOf(QTreeWidgetItem *item) const
{
    QList<int> path;
    if (!item)
        return path;
    const QVariantList stored = item->data(0, pathRole).toList();
    for (const QVariant &entry : stored)
        path.append(entry.toInt());
    return path;
}

void OutlinePanel::addBookmark()
{
    if (!m_session || !m_session->isLoaded() || !m_session->document()->isPdf())
        return;
    const int page = m_session->currentPage();
    bool accepted = false;
    const QString title = QInputDialog::getText(
        this, tr("Add bookmark"), tr("Name for page %1:").arg(page + 1), QLineEdit::Normal,
        tr("Page %1").arg(page + 1), &accepted);
    if (!accepted || title.trimmed().isEmpty())
        return;
    if (!m_session->addBookmark(title.trimmed(), page))
        return;
}

void OutlinePanel::addChildBookmark()
{
    if (!m_session || !m_session->isLoaded() || !m_session->document()->isPdf())
        return;
    QTreeWidgetItem *item = m_tree->currentItem();
    if (!item)
        return;
    const int page = m_session->currentPage();
    bool accepted = false;
    const QString title = QInputDialog::getText(
        this, tr("Add sub-bookmark"), tr("Name for page %1:").arg(page + 1), QLineEdit::Normal,
        tr("Page %1").arg(page + 1), &accepted);
    if (!accepted || title.trimmed().isEmpty())
        return;
    m_session->addChildBookmark(pathOf(item), title.trimmed(), page);
}

void OutlinePanel::renameBookmark()
{
    if (!m_session || !m_session->isLoaded() || !m_session->document()->isPdf())
        return;
    QTreeWidgetItem *item = m_tree->currentItem();
    if (!item)
        return;
    bool accepted = false;
    const QString title = QInputDialog::getText(this, tr("Rename bookmark"), tr("Name:"),
                                                QLineEdit::Normal, item->text(0), &accepted);
    if (!accepted || title.trimmed().isEmpty())
        return;
    m_session->renameBookmark(pathOf(item), title.trimmed());
}

void OutlinePanel::removeBookmark()
{
    if (!m_session || !m_session->isLoaded() || !m_session->document()->isPdf())
        return;
    QTreeWidgetItem *item = m_tree->currentItem();
    if (!item)
        return;
    m_session->removeBookmark(pathOf(item));
}

void OutlinePanel::moveBookmark(int delta)
{
    if (!m_session || !m_session->isLoaded() || !m_session->document()->isPdf())
        return;
    QTreeWidgetItem *item = m_tree->currentItem();
    if (!item)
        return;
    m_session->moveBookmark(pathOf(item), delta);
}

void OutlinePanel::appendNodes(QTreeWidgetItem *parent, const QList<core::OutlineNode> &nodes,
                               const QList<int> &prefix)
{
    for (int index = 0; index < nodes.size(); ++index) {
        const core::OutlineNode &node = nodes.at(index);
        auto *item = new QTreeWidgetItem;
        item->setText(0, node.title.isEmpty() ? tr("Untitled") : node.title);
        item->setData(0, pageIndexRole, node.pageIndex);
        QVariantList path;
        for (int step : prefix)
            path.append(step);
        path.append(index);
        item->setData(0, pathRole, path);

        QFont font = item->font(0);
        font.setBold(node.bold);
        font.setItalic(node.italic);
        item->setFont(0, font);
        if (node.color.isValid())
            item->setForeground(0, node.color);

        if (node.pageIndex >= 0) {
            item->setToolTip(0, tr("Page %1").arg(node.pageIndex + 1));
            item->setText(1, QString::number(node.pageIndex + 1));
            item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        }

        if (parent)
            parent->addChild(item);
        else
            m_tree->addTopLevelItem(item);

        appendNodes(item, node.children, pathOf(item));
        item->setExpanded(node.openByDefault);
    }
}

void OutlinePanel::rebuild()
{
    // Remember which branches were open and what was selected, so an edit
    // elsewhere does not collapse the tree under the reader.
    QSet<QString> expandedPaths;
    const std::function<void(QTreeWidgetItem *)> collect =
        [this, &expandedPaths, &collect](QTreeWidgetItem *item) {
            if (item->isExpanded()) {
                QStringList key;
                for (int step : pathOf(item))
                    key << QString::number(step);
                expandedPaths.insert(key.join(QLatin1Char('/')));
            }
            for (int index = 0; index < item->childCount(); ++index)
                collect(item->child(index));
        };
    for (int index = 0; index < m_tree->topLevelItemCount(); ++index)
        collect(m_tree->topLevelItem(index));
    const QList<int> selectedPath = pathOf(m_tree->currentItem());

    m_tree->clear();

    auto *stack = qobject_cast<QStackedWidget *>(m_tree->parentWidget()->parentWidget());
    const bool hasOutline = m_session && m_session->document()
        && !m_session->document()->outline().isEmpty();

    if (hasOutline) {
        appendNodes(nullptr, m_session->document()->outline(), {});
        m_tree->resizeColumnToContents(1);
        const std::function<void(QTreeWidgetItem *)> restore =
            [this, &expandedPaths, &selectedPath, &restore](QTreeWidgetItem *item) {
                QStringList key;
                for (int step : pathOf(item))
                    key << QString::number(step);
                if (expandedPaths.contains(key.join(QLatin1Char('/'))))
                    item->setExpanded(true);
                if (!selectedPath.isEmpty() && pathOf(item) == selectedPath)
                    m_tree->setCurrentItem(item);
                for (int index = 0; index < item->childCount(); ++index)
                    restore(item->child(index));
            };
        for (int index = 0; index < m_tree->topLevelItemCount(); ++index)
            restore(m_tree->topLevelItem(index));
        if (!m_filter->text().isEmpty())
            Q_EMIT m_filter->textChanged(m_filter->text());
    }

    if (stack)
        stack->setCurrentIndex(hasOutline ? 0 : 1);

    const bool pdf = m_session && m_session->isLoaded() && m_session->document()->isPdf();
    m_addButton->setEnabled(pdf);
}

} // namespace sweet::ui
