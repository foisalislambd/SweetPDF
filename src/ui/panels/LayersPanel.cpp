#include "ui/panels/LayersPanel.h"

#include "core/pdf/PdfDocument.h"
#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QScrollArea>
#include <QStackedLayout>
#include <QVBoxLayout>

namespace sweet::ui {

LayersPanel::LayersPanel(QWidget *parent)
    : QWidget(parent)
{
    m_stack = new QStackedLayout(this);
    m_stack->setContentsMargins(0, 0, 0, 0);

    auto *page = new QWidget(this);
    auto *pageLayout = new QVBoxLayout(page);
    pageLayout->setContentsMargins(0, 0, 0, 0);
    pageLayout->setSpacing(0);

    auto *configRow = new QWidget(page);
    auto *configLayout = new QHBoxLayout(configRow);
    configLayout->setContentsMargins(12, 8, 12, 0);
    auto *configLabel = new QLabel(tr("Preset:"), configRow);
    configLayout->addWidget(configLabel);
    m_configs = new QComboBox(configRow);
    m_configs->setAccessibleName(tr("Layer preset"));
    configLabel->setBuddy(m_configs);
    configLayout->addWidget(m_configs, 1);
    configRow->setVisible(false);
    configRow->setObjectName(QStringLiteral("LayerConfigRow"));
    pageLayout->addWidget(configRow);
    connect(m_configs, &QComboBox::activated, this, [this](int row) {
        if (!m_session || m_writing || row < 0)
            return;
        m_writing = true;
        m_configRow = row;
        const int index = m_configs->itemData(row).toInt();
        const bool applied = m_session->selectLayerConfig(index);
        m_writing = false;
        if (!applied)
            m_configRow = -1;
        rebuild();
    });

    m_summary = new QLabel(page);
    m_summary->setObjectName(QStringLiteral("SectionLabel"));
    m_summary->setContentsMargins(12, 8, 12, 4);
    m_summary->setWordWrap(true);
    pageLayout->addWidget(m_summary);

    auto *bulk = new QHBoxLayout;
    bulk->setContentsMargins(12, 2, 12, 4);
    const auto bulkButton = [this, page, bulk](const QString &label, bool enabled) {
        auto *button = new QPushButton(label, page);
        connect(button, &QPushButton::clicked, this, [this, enabled] {
            if (!m_session || !m_session->isLoaded())
                return;
            m_writing = true;
            for (const core::OptionalLayer &layer : m_session->document()->layers())
                m_session->setLayerEnabled(layer.index, enabled);
            m_writing = false;
            rebuild();
        });
        bulk->addWidget(button);
    };
    bulkButton(tr("Show all"), true);
    bulkButton(tr("Hide all"), false);
    pageLayout->addLayout(bulk);

    auto *scroll = new QScrollArea(page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_list = new QWidget(scroll);
    m_listLayout = new QVBoxLayout(m_list);
    m_listLayout->setContentsMargins(12, 4, 12, 12);
    m_listLayout->setSpacing(6);
    m_listLayout->addStretch(1);
    scroll->setWidget(m_list);
    pageLayout->addWidget(scroll, 1);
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
                               .icon(QStringLiteral("layers"),
                                     Theme::instance().palette().textMuted)
                               .pixmap(32, 32));
    };
    retint();
    connect(&Theme::instance(), &Theme::changed, this, retint);
    emptyLayout->addWidget(m_glyph);

    auto *heading = new QLabel(tr("No layers"), empty);
    heading->setObjectName(QStringLiteral("PanelTitle"));
    heading->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(heading);

    auto *hint = new QLabel(tr("Optional content groups in the PDF are listed here. "
                               "Hiding one redraws the pages."),
                            empty);
    hint->setObjectName(QStringLiteral("SectionLabel"));
    hint->setAlignment(Qt::AlignCenter);
    hint->setWordWrap(true);
    emptyLayout->addWidget(hint);
    emptyLayout->addStretch(2);
    m_stack->addWidget(empty);

    rebuild();
}

void LayersPanel::setSession(core::DocumentSession *session)
{
    if (m_session)
        m_session->disconnect(this);
    m_session = session;
    m_configRow = -1; // A preset row from the previous document means nothing here.
    if (m_session) {
        connect(m_session, &core::DocumentSession::documentChanged, this, &LayersPanel::rebuild);
    }
    rebuild();
}

void LayersPanel::rebuild()
{
    while (QLayoutItem *item = m_listLayout->takeAt(0)) {
        if (QWidget *widget = item->widget())
            widget->deleteLater();
        delete item;
    }
    m_listLayout->addStretch(1);

    QList<core::LayerConfig> configs;
    QList<core::OptionalLayer> layers;
    if (m_session && m_session->isLoaded()) {
        configs = m_session->document()->layerConfigs();
        layers = m_session->document()->layers();
    }

    const QSignalBlocker blocker(m_configs);
    m_configs->clear();
    for (const core::LayerConfig &config : configs)
        m_configs->addItem(config.name, config.index);
    if (auto *row = findChild<QWidget *>(QStringLiteral("LayerConfigRow")))
        row->setVisible(!configs.isEmpty());
    if (m_configRow >= 0 && m_configRow < m_configs->count())
        m_configs->setCurrentIndex(m_configRow);

    for (const core::OptionalLayer &layer : layers) {
        auto *box = new QCheckBox(layer.name, m_list);
        box->setChecked(layer.enabled);
        const int index = layer.index;
        connect(box, &QCheckBox::toggled, this, [this, index](bool enabled) {
            if (!m_session || m_writing)
                return;
            m_writing = true;
            m_session->setLayerEnabled(index, enabled);
            m_writing = false;
        });
        m_listLayout->insertWidget(m_listLayout->count() - 1, box);
    }

    int visible = 0;
    for (const core::OptionalLayer &layer : layers)
        visible += layer.enabled ? 1 : 0;
    m_summary->setText(tr("%n layer(s), %1 visible", nullptr, layers.size()).arg(visible));
    m_stack->setCurrentIndex(layers.isEmpty() ? 1 : 0);
}

} // namespace sweet::ui
