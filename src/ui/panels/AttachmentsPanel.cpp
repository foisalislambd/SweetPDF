#include "ui/panels/AttachmentsPanel.h"

#include "core/pdf/PdfDocument.h"
#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QStackedLayout>
#include <QVBoxLayout>

namespace sweet::ui {
namespace {
constexpr int nameRole = Qt::UserRole + 1;
constexpr int documentLevelRole = Qt::UserRole + 2;
} // namespace

AttachmentsPanel::AttachmentsPanel(QWidget *parent)
    : QWidget(parent)
{
    m_stack = new QStackedLayout(this);
    m_stack->setContentsMargins(0, 0, 0, 0);

    auto *page = new QWidget(this);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(0);

    m_summary = new QLabel(page);
    m_summary->setObjectName(QStringLiteral("SectionLabel"));
    m_summary->setContentsMargins(12, 8, 12, 4);
    m_summary->setWordWrap(true);
    pageLayout->addWidget(m_summary);

    m_filter = new QLineEdit(page);
    m_filter->setPlaceholderText(tr("Filter attachments…"));
    m_filter->setClearButtonEnabled(true);
    m_filter->setAccessibleName(tr("Filter attachments"));
    pageLayout->addWidget(m_filter);
    connect(m_filter, &QLineEdit::textChanged, this, [this](const QString &text) {
        for (int row = 0; row < m_files->count(); ++row) {
            QListWidgetItem *item = m_files->item(row);
            item->setHidden(!text.isEmpty()
                            && !item->text().contains(text, Qt::CaseInsensitive));
        }
    });

    m_files = new QListWidget(page);
    m_files->setFrameShape(QFrame::NoFrame);
    m_files->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_files->setContextMenuPolicy(Qt::CustomContextMenu);
    m_files->setAccessibleName(tr("Embedded files"));
    pageLayout->addWidget(m_files, 1);
    connect(m_files, &QListWidget::customContextMenuRequested, this, [this](const QPoint &at) {
        QListWidgetItem *item = m_files->itemAt(at);
        if (!item)
            return;
        m_files->setCurrentItem(item);
        const bool documentLevel = item->data(documentLevelRole).toBool();
        QMenu menu(this);
        QAction *rename = menu.addAction(icon(QStringLiteral("edit-text")), tr("Rename…"), this,
                                         &AttachmentsPanel::renameSelected);
        rename->setEnabled(documentLevel);
        menu.addAction(icon(QStringLiteral("download")), tr("Save…"), this, [this, item] {
            Q_EMIT saveRequested(m_files->row(item));
        });
        menu.addSeparator();
        QAction *remove = menu.addAction(icon(QStringLiteral("trash")), tr("Remove"), this,
                                         &AttachmentsPanel::removeSelected);
        remove->setEnabled(documentLevel);
        menu.exec(m_files->viewport()->mapToGlobal(at));
    });

    auto *buttons = new QHBoxLayout;
    buttons->setContentsMargins(8, 4, 8, 8);
    auto *add = new QPushButton(tr("Attach…"), page);
    add->setIcon(icon(QStringLiteral("attachment")));
    connect(add, &QPushButton::clicked, this, &AttachmentsPanel::addRequested);
    auto *save = new QPushButton(tr("Save…"), page);
    m_save = save;
    save->setEnabled(false);
    save->setIcon(icon(QStringLiteral("download")));
    connect(save, &QPushButton::clicked, this, [this] {
        const int row = m_files->currentRow();
        if (row < 0) {
            Q_EMIT statusMessage(tr("Select an embedded file first."));
            return;
        }
        Q_EMIT saveRequested(row);
    });
    auto *rename = new QPushButton(tr("Rename…"), page);
    m_rename = rename;
    rename->setEnabled(false);
    rename->setIcon(icon(QStringLiteral("edit-text")));
    rename->setAccessibleName(tr("Rename selected attachment"));
    rename->setToolTip(tr("Rename the selected embedded file. This can be undone."));
    connect(rename, &QPushButton::clicked, this, &AttachmentsPanel::renameSelected);
    auto *remove = new QPushButton(tr("Remove"), page);
    m_remove = remove;
    remove->setEnabled(false);
    remove->setIcon(icon(QStringLiteral("trash")));
    remove->setAccessibleName(tr("Remove selected attachment"));
    remove->setToolTip(tr("Remove the selected embedded file. This can be undone."));
    connect(remove, &QPushButton::clicked, this, &AttachmentsPanel::removeSelected);
    buttons->addWidget(add);
    buttons->addWidget(save);
    buttons->addWidget(rename);
    buttons->addWidget(remove);
    connect(m_files, &QListWidget::currentRowChanged, this, [this](int row) {
        m_save->setEnabled(row >= 0);
        QListWidgetItem *item = row >= 0 ? m_files->item(row) : nullptr;
        const bool documentLevel = item && item->data(documentLevelRole).toBool();
        m_rename->setEnabled(documentLevel);
        m_remove->setEnabled(documentLevel);
    });
    connect(m_files, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem *item) { Q_EMIT saveRequested(m_files->row(item)); });
    pageLayout->addLayout(buttons);
    m_stack->addWidget(page);

    auto *empty = new QWidget(this);
    auto *emptyLayout = new QVBoxLayout(empty);
    emptyLayout->setContentsMargins(22, 32, 22, 22);
    emptyLayout->setSpacing(10);
    emptyLayout->addStretch(1);

    m_glyph = new QLabel(empty);
    m_glyph->setAlignment(Qt::AlignCenter);
    const auto retint = [this] {
        m_glyph->setPixmap(Theme::instance()
                               .icon(QStringLiteral("attachment"),
                                     Theme::instance().palette().textMuted)
                               .pixmap(32, 32));
    };
    retint();
    connect(&Theme::instance(), &Theme::changed, this, retint);
    emptyLayout->addWidget(m_glyph);

    auto *heading = new QLabel(tr("No attachments"), empty);
    heading->setObjectName(QStringLiteral("PanelTitle"));
    heading->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(heading);

    auto *hint = new QLabel(tr("Files embedded in the PDF are listed here. Attach one, or "
                               "select one and save it to disk."),
                            empty);
    hint->setObjectName(QStringLiteral("SectionLabel"));
    hint->setAlignment(Qt::AlignCenter);
    hint->setWordWrap(true);
    emptyLayout->addWidget(hint);
    auto *attach = new QPushButton(tr("Attach a file…"), empty);
    attach->setIcon(icon(QStringLiteral("attachment")));
    connect(attach, &QPushButton::clicked, this, &AttachmentsPanel::addRequested);
    emptyLayout->addWidget(attach, 0, Qt::AlignHCenter);
    emptyLayout->addStretch(2);
    m_stack->addWidget(empty);

    rebuild();
}

void AttachmentsPanel::setSession(core::DocumentSession *session)
{
    if (m_session)
        m_session->disconnect(this);
    m_session = session;
    if (m_session) {
        connect(m_session, &core::DocumentSession::documentChanged, this,
                &AttachmentsPanel::rebuild);
    }
    rebuild();
}

void AttachmentsPanel::rebuild()
{
    const int previousRow = m_files->currentRow();
    m_files->clear();

    QList<core::EmbeddedFile> files;
    if (m_session && m_session->isLoaded())
        files = m_session->document()->embeddedFiles();

    const QLocale locale;
    for (const core::EmbeddedFile &file : files) {
        const QString name = file.name.isEmpty() ? tr("Unnamed file") : file.name;
        QString label = name;
        if (file.size >= 0)
            label += QStringLiteral("  ·  ") + locale.formattedDataSize(file.size);
        if (!file.mimeType.isEmpty())
            label += QStringLiteral("  ·  ") + file.mimeType;
        auto *item = new QListWidgetItem(label, m_files);
        item->setData(nameRole, file.name);
        // Document-level files live in the name tree; annotation attachments
        // belong to their annotation and removeEmbeddedFile cannot reach them.
        item->setData(documentLevelRole, file.nameTreeIndex >= 0);
        item->setToolTip(file.nameTreeIndex >= 0
                             ? label
                             : tr("%1\nAttached to page %2").arg(label).arg(file.pageIndex + 1));
    }

    qint64 totalSize = 0;
    for (const core::EmbeddedFile &file : files)
        totalSize += qMax<qint64>(0, file.size);
    m_summary->setText(files.isEmpty()
                           ? tr("No embedded files")
                           : tr("%n embedded file(s) · %1", nullptr, files.size())
                                 .arg(locale.formattedDataSize(totalSize)));
    if (previousRow >= 0 && previousRow < m_files->count())
        m_files->setCurrentRow(previousRow);
    m_filter->setVisible(files.size() > 6);
    m_stack->setCurrentIndex(files.isEmpty() ? 1 : 0);
}

void AttachmentsPanel::renameSelected()
{
    QListWidgetItem *item = m_files->currentItem();
    if (!item || !m_session || !m_session->isLoaded()) {
        Q_EMIT statusMessage(tr("Select an embedded file first."));
        return;
    }
    if (!item->data(documentLevelRole).toBool()) {
        Q_EMIT statusMessage(tr("That file is attached to a page annotation, so it cannot be "
                                "renamed here."));
        return;
    }
    const QString oldName = item->data(nameRole).toString();
    bool accepted = false;
    const QString typed = QInputDialog::getText(this, tr("Rename attachment"),
                                                tr("New name for “%1”:").arg(oldName),
                                                QLineEdit::Normal, oldName, &accepted);
    if (!accepted)
        return;
    const QString newName = typed.trimmed();
    if (newName.isEmpty()) {
        QMessageBox::warning(this, tr("Rename attachment"),
                             tr("Give the attachment a name first."));
        return;
    }
    if (newName == oldName)
        return;
    // The name tree keys files by name, so a clash is refused up front with a
    // clear message instead of a bare failure from the rename itself. The
    // comparison is exact, matching how the core looks names up.
    for (const core::EmbeddedFile &file : m_session->document()->embeddedFiles()) {
        if (file.nameTreeIndex >= 0 && file.name == newName) {
            QMessageBox::warning(
                this, tr("Rename attachment"),
                tr("An attachment called “%1” already exists. Choose another name.")
                    .arg(newName));
            return;
        }
    }
    if (m_session->renameEmbeddedFile(oldName, newName))
        Q_EMIT statusMessage(tr("Renamed “%1” to “%2”.").arg(oldName, newName));
    else
        Q_EMIT statusMessage(tr("Could not rename “%1”.").arg(oldName));
}

void AttachmentsPanel::removeSelected()
{
    QListWidgetItem *item = m_files->currentItem();
    if (!item || !m_session) {
        Q_EMIT statusMessage(tr("Select an embedded file first."));
        return;
    }
    if (!item->data(documentLevelRole).toBool()) {
        Q_EMIT statusMessage(tr("That file is attached to a page annotation, so it is removed "
                                "with the annotation, not here."));
        return;
    }
    const QString name = item->data(nameRole).toString();
    const auto answer = QMessageBox::question(
        this, tr("Remove attachment"),
        tr("Remove “%1” from this PDF? You can undo this.").arg(name),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;
    if (m_session->removeEmbeddedFile(name))
        Q_EMIT statusMessage(tr("Removed “%1”.").arg(name));
    else
        Q_EMIT statusMessage(tr("Could not remove “%1”.").arg(name));
}

} // namespace sweet::ui
