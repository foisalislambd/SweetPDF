#include "ui/panels/AttachmentsPanel.h"

#include "core/pdf/PdfDocument.h"
#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QPushButton>
#include <QStackedLayout>
#include <QVBoxLayout>

namespace sweet::ui {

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
    pageLayout->addWidget(m_files, 1);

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
    buttons->addWidget(add);
    buttons->addWidget(save);
    connect(m_files, &QListWidget::currentRowChanged, this,
            [this](int row) { m_save->setEnabled(row >= 0); });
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
        item->setToolTip(label);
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

} // namespace sweet::ui
