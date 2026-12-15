#include "ui/panels/FormsPanel.h"

#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QEvent>
#include <QMessageBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedLayout>
#include <QTimer>
#include <QVBoxLayout>

namespace sweet::ui {
namespace {

/// What to show as the field's caption: the author's tooltip if there is one,
/// otherwise the field name with its path stripped off.
QString captionFor(const core::FormField &field)
{
    if (!field.label.isEmpty())
        return field.label;
    const QString name = field.name.section(QLatin1Char('.'), -1);
    return name.isEmpty() ? core::forms::displayName(field.type) : name;
}

} // namespace

FormsPanel::FormsPanel(QWidget *parent)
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

    auto *scroll = new QScrollArea(page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_fields = new QWidget(scroll);
    m_fieldsLayout = new QVBoxLayout(m_fields);
    m_fieldsLayout->setContentsMargins(12, 4, 12, 12);
    m_fieldsLayout->setSpacing(10);
    m_fieldsLayout->addStretch(1);
    scroll->setWidget(m_fields);
    pageLayout->addWidget(scroll, 1);

    // Authoring properties for the selected field. The widgets live outside
    // the rebuilt rows so toggling one does not delete the control being
    // clicked when the list refreshes underneath it.
    auto *properties = new QWidget(page);
    auto *propertyLayout = new QVBoxLayout(properties);
    propertyLayout->setContentsMargins(12, 4, 12, 4);
    propertyLayout->setSpacing(4);
    m_propertyHeading = new QLabel(tr("Field properties"), properties);
    m_propertyHeading->setObjectName(QStringLiteral("SectionLabel"));
    m_propertyHeading->setWordWrap(true);
    propertyLayout->addWidget(m_propertyHeading);

    auto *maxLengthRow = new QHBoxLayout;
    auto *maxLengthLabel = new QLabel(tr("Max length:"), properties);
    m_maxLength = new QSpinBox(properties);
    m_maxLength->setRange(0, 100000);
    // 0 is the core's "no limit", so it reads as words, not as a limit of 0.
    m_maxLength->setSpecialValueText(tr("No limit"));
    m_maxLength->setAccessibleName(tr("Maximum length of selected field"));
    m_maxLength->setToolTip(tr("Longest text the selected field accepts. "
                               "“No limit” removes the limit. This can be undone."));
    maxLengthLabel->setBuddy(m_maxLength);
    maxLengthRow->addWidget(maxLengthLabel);
    maxLengthRow->addWidget(m_maxLength, 1);
    propertyLayout->addLayout(maxLengthRow);
    connect(m_maxLength, &QSpinBox::valueChanged, this, [this](int value) {
        if (!m_session || m_populatingProperties || m_selectedObject == 0)
            return;
        // No rebuild: the limit does not change how the row renders, and
        // rebuilding would delete the spin box mid-step. Consecutive steps
        // merge into one undo step in the session command.
        m_writing = true;
        m_session->setFormMaxLength(m_selectedPage, m_selectedObject, value);
        m_writing = false;
    });

    const auto propertyBox = [properties, propertyLayout](const QString &label,
                                                                const QString &accessible) {
        auto *box = new QCheckBox(label, properties);
        box->setAccessibleName(accessible);
        propertyLayout->addWidget(box);
        return box;
    };
    m_required = propertyBox(tr("Required"), tr("Selected field is required"));
    m_required->setToolTip(tr("The field must be filled in. This can be undone."));
    connect(m_required, &QCheckBox::toggled, this, [this](bool checked) {
        if (!m_session || m_populatingProperties || m_selectedObject == 0)
            return;
        m_writing = true;
        m_session->setFormRequired(m_selectedPage, m_selectedObject, checked);
        m_writing = false;
        scheduleRebuild(); // The caption's "*" and the summary follow.
    });
    m_readOnly = propertyBox(tr("Read-only"), tr("Selected field is read-only"));
    m_readOnly->setToolTip(tr("The field cannot be filled in. This can be undone."));
    connect(m_readOnly, &QCheckBox::toggled, this, [this](bool checked) {
        if (!m_session || m_populatingProperties || m_selectedObject == 0)
            return;
        m_writing = true;
        m_session->setFormReadOnly(m_selectedPage, m_selectedObject, checked);
        m_writing = false;
        scheduleRebuild(); // The row's editor enables or disables to match.
    });
    m_editableCombo = propertyBox(tr("Editable combo box"),
                                  tr("Selected combo box accepts typed text"));
    m_editableCombo->setToolTip(
        tr("The combo box also accepts typed text. This can be undone."));
    connect(m_editableCombo, &QCheckBox::toggled, this, [this](bool checked) {
        if (!m_session || m_populatingProperties || m_selectedObject == 0)
            return;
        m_writing = true;
        m_session->setFormEditableCombo(m_selectedPage, m_selectedObject, checked);
        m_writing = false;
        scheduleRebuild(); // The row combo becomes editable (or stops being).
    });
    m_multiSelect = propertyBox(tr("Multi-select list"),
                                tr("Selected list box accepts several choices"));
    m_multiSelect->setToolTip(tr("The list box accepts several choices. This can be undone."));
    connect(m_multiSelect, &QCheckBox::toggled, this, [this](bool checked) {
        if (!m_session || m_populatingProperties || m_selectedObject == 0)
            return;
        m_writing = true;
        m_session->setFormMultiSelect(m_selectedPage, m_selectedObject, checked);
        m_writing = false;
        scheduleRebuild();
    });
    pageLayout->addWidget(properties);

    auto *reset = new QPushButton(tr("Reset form"), page);
    reset->setIcon(icon(QStringLiteral("undo")));
    reset->setContentsMargins(12, 0, 12, 0);
    connect(reset, &QPushButton::clicked, this, [this] {
        if (!m_session || !m_session->isLoaded())
            return;
        if (QMessageBox::question(this, tr("Reset form"),
                                  tr("Put every field back to its original value? "
                                     "You can undo this."))
            != QMessageBox::Yes)
            return;
        QString error;
        const bool done = m_session->applyStructuralEdit(
            tr("Reset form"),
            [](core::PdfDocument &document) { core::forms::resetAll(document); }, &error);
        Q_EMIT statusMessage(done ? tr("Form reset to its original values.") : error);
    });
    pageLayout->addWidget(reset);
    m_stack->addWidget(page);

    m_emptyState = new QWidget(this);
    auto *emptyLayout = new QVBoxLayout(m_emptyState);
    emptyLayout->setContentsMargins(22, 32, 22, 22);
    emptyLayout->setSpacing(10);
    emptyLayout->addStretch(1);

    m_glyph = new QLabel(m_emptyState);
    m_glyph->setAlignment(Qt::AlignCenter);
    const auto retint = [this] {
        m_glyph->setPixmap(Theme::instance()
                               .icon(QStringLiteral("form"),
                                     Theme::instance().palette().textMuted)
                               .pixmap(32, 32));
    };
    retint();
    connect(&Theme::instance(), &Theme::changed, this, retint);
    emptyLayout->addWidget(m_glyph);

    auto *heading = new QLabel(tr("No form fields"), m_emptyState);
    heading->setObjectName(QStringLiteral("PanelTitle"));
    heading->setAlignment(Qt::AlignCenter);
    emptyLayout->addWidget(heading);

    auto *hint = new QLabel(tr("When a PDF has fillable boxes they are listed here, page by "
                               "page."),
                            m_emptyState);
    hint->setObjectName(QStringLiteral("SectionLabel"));
    hint->setAlignment(Qt::AlignCenter);
    hint->setWordWrap(true);
    emptyLayout->addWidget(hint);
    emptyLayout->addStretch(2);
    m_stack->addWidget(m_emptyState);

    m_rebuildTimer = new QTimer(this);
    m_rebuildTimer->setSingleShot(true);
    m_rebuildTimer->setInterval(80);
    connect(m_rebuildTimer, &QTimer::timeout, this, &FormsPanel::rebuild);

    rebuild();
}

void FormsPanel::setSession(core::DocumentSession *session)
{
    if (m_session)
        m_session->disconnect(this);

    m_session = session;
    if (m_session) {
        connect(m_session, &core::DocumentSession::documentChanged, this,
                &FormsPanel::scheduleRebuild);
        connect(m_session, &core::DocumentSession::formsChanged, this, [this] {
            if (!m_writing)
                scheduleRebuild();
        });
    }
    rebuild();
}

void FormsPanel::scheduleRebuild()
{
    m_rebuildTimer->start();
}

void FormsPanel::clearRows()
{
    while (QLayoutItem *item = m_fieldsLayout->takeAt(0)) {
        if (QWidget *widget = item->widget())
            widget->deleteLater();
        delete item;
    }
    m_fieldsLayout->addStretch(1);
}

void FormsPanel::rebuild()
{
    clearRows();
    m_fieldCount = 0;

    QList<core::FormField> fields;
    if (m_session && m_session->isLoaded() && m_session->document()->isPdf())
        fields = core::forms::all(*m_session->document());

    int lastPage = -1;
    int filled = 0;
    int requiredEmpty = 0;
    QList<core::FormField> shown;
    for (const core::FormField &field : fields) {
        if (field.type == core::FieldType::PushButton || field.type == core::FieldType::Unknown)
            continue;

        if (field.pageIndex != lastPage) {
            lastPage = field.pageIndex;
            auto *header = new QLabel(tr("Page %1").arg(field.pageIndex + 1), m_fields);
            header->setObjectName(QStringLiteral("SectionLabel"));
            m_fieldsLayout->insertWidget(m_fieldsLayout->count() - 1, header);
        }

        addRow(field);
        shown.append(field);
        ++m_fieldCount;
        const bool hasValue = !field.value.trimmed().isEmpty()
            && field.value != QStringLiteral("Off");
        filled += hasValue ? 1 : 0;
        requiredEmpty += (field.required && !hasValue) ? 1 : 0;
    }

    QString summary = tr("%1 of %n field(s) filled in", nullptr, m_fieldCount).arg(filled);
    if (requiredEmpty > 0)
        summary += tr(" · %n required still empty", nullptr, requiredEmpty);
    m_summary->setText(summary);
    m_stack->setCurrentIndex(m_fieldCount == 0 ? 1 : 0);

    // Keep the property editors on a real field: the focused one if it is
    // still there, otherwise the first, so the section is never dead space.
    bool selectionShown = false;
    for (const core::FormField &field : shown)
        selectionShown = selectionShown || field.objectNumber == m_selectedObject;
    if (!selectionShown && !shown.isEmpty()) {
        m_selectedPage = shown.first().pageIndex;
        m_selectedObject = shown.first().objectNumber;
    }
    if (shown.isEmpty()) {
        m_selectedPage = -1;
        m_selectedObject = 0;
    }
    refreshProperties(shown);
}

bool FormsPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::FocusIn && watched->isWidgetType()) {
        const int page = watched->property("sweetFieldPage").toInt();
        const int object = watched->property("sweetFieldObject").toInt();
        if (object != 0) {
            selectField(page, object);
            Q_EMIT fieldActivated(page, object);
        }
    }
    if (event->type() == QEvent::FocusOut && watched->property("sweetMultilineField").toBool()) {
        if (auto *edit = qobject_cast<QPlainTextEdit *>(watched)) {
            const int page = edit->property("sweetFieldPage").toInt();
            const int object = edit->property("sweetFieldObject").toInt();
            if (m_session && object != 0) {
                m_writing = true;
                m_session->setFormValue(page, object, edit->toPlainText());
                m_writing = false;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void FormsPanel::addRow(const core::FormField &field)
{
    auto *row = new QWidget(m_fields);
    auto *layout = new QVBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(3);

    const int pageIndex = field.pageIndex;
    const int objectNumber = field.objectNumber;

    // Committing a value writes it into the document; the guard stops the
    // resulting change signal from rebuilding the row being edited.
    const auto commit = [this, pageIndex, objectNumber](const QString &value) {
        if (!m_session)
            return;
        m_writing = true;
        m_session->setFormValue(pageIndex, objectNumber, value);
        m_writing = false;
    };
    const auto announce = [this, pageIndex, objectNumber] {
        selectField(pageIndex, objectNumber);
        Q_EMIT fieldActivated(pageIndex, objectNumber);
    };

    QLabel *caption = nullptr;
    if (field.type != core::FieldType::Checkbox && field.type != core::FieldType::RadioButton) {
        caption = new QLabel(captionFor(field), row);
        caption->setWordWrap(true);
        if (field.required)
            caption->setText(caption->text() + QStringLiteral(" *"));
        layout->addWidget(caption);
    }
    const auto wireEditor = [this, caption, announce, &field](QWidget *editor) {
        editor->setAccessibleName(captionFor(field));
        if (caption)
            caption->setBuddy(editor);
        editor->installEventFilter(this);
        editor->setProperty("sweetFieldPage", field.pageIndex);
        editor->setProperty("sweetFieldObject", field.objectNumber);
        Q_UNUSED(announce);
    };

    switch (field.type) {
    case core::FieldType::Checkbox:
    case core::FieldType::RadioButton: {
        auto *box = new QCheckBox(captionFor(field), row);
        box->setChecked(!field.value.isEmpty() && field.value != QStringLiteral("Off"));
        box->setEnabled(!field.readOnly);
        const QString onState = m_session
            ? core::forms::onStateOf(*m_session->document(), pageIndex, objectNumber)
            : QStringLiteral("Yes");
        connect(box, &QCheckBox::toggled, row, [commit, onState](bool checked) {
            commit(checked ? onState : QStringLiteral("Off"));
        });
        connect(box, &QCheckBox::clicked, row, announce);
        wireEditor(box);
        layout->addWidget(box);
        break;
    }
    case core::FieldType::ComboBox:
    case core::FieldType::ListBox: {
        auto *combo = new QComboBox(row);
        combo->addItems(field.options);
        if (!field.value.isEmpty() && combo->findText(field.value) < 0)
            combo->addItem(field.value);
        // An editable combo accepts typed text as well as its options; a
        // combo with no options at all can only be typed into.
        combo->setEditable(field.type == core::FieldType::ComboBox && !field.readOnly
                           && (field.editableCombo || field.options.isEmpty()));
        combo->setCurrentText(field.value);
        combo->setEnabled(!field.readOnly);
        connect(combo, &QComboBox::currentTextChanged, row, commit);
        wireEditor(combo);
        layout->addWidget(combo);
        break;
    }
    case core::FieldType::Text: {
        if (field.multiline) {
            auto *edit = new QPlainTextEdit(field.value, row);
            edit->setFixedHeight(72);
            edit->setReadOnly(field.readOnly);
            edit->setPlaceholderText(field.required ? tr("Required") : QString());
            // Multi-line text is committed when focus leaves (see eventFilter),
            // not per keystroke: one undo step per edit, not per character.
            edit->setProperty("sweetMultilineField", true);
            wireEditor(edit);
            layout->addWidget(edit);
        } else {
            auto *edit = new QLineEdit(field.value, row);
            edit->setReadOnly(field.readOnly);
            edit->setPlaceholderText(field.required ? tr("Required") : QString());
            connect(edit, &QLineEdit::editingFinished, row, [edit, commit] {
                commit(edit->text());
            });
            wireEditor(edit);
            layout->addWidget(edit);
        }
        break;
    }
    case core::FieldType::Signature: {
        QString text = tr("Not signed");
        switch (field.signature) {
        case core::SignatureStatus::Valid:
            text = tr("Signature is valid");
            break;
        case core::SignatureStatus::Invalid:
            text = tr("Signature is invalid");
            break;
        case core::SignatureStatus::BrokenByEdits:
            text = tr("Signature does not cover the latest changes");
            break;
        case core::SignatureStatus::Unchecked:
            text = field.signed_ ? tr("Signed, but it could not be checked") : tr("Not signed");
            break;
        case core::SignatureStatus::Unsigned:
        case core::SignatureStatus::NotApplicable:
            text = tr("Not signed");
            break;
        }
        auto *state = new QLabel(text, row);
        state->setObjectName(QStringLiteral("SectionLabel"));
        state->setWordWrap(true);
        layout->addWidget(state);
        break;
    }
    case core::FieldType::PushButton:
    case core::FieldType::Unknown:
        break;
    }

    auto *link = new QPushButton(tr("Show on page %1").arg(pageIndex + 1), row);
    link->setFlat(true);
    link->setCursor(Qt::PointingHandCursor);
    connect(link, &QPushButton::clicked, row, announce);
    layout->addWidget(link);

    m_fieldsLayout->insertWidget(m_fieldsLayout->count() - 1, row);
}

void FormsPanel::selectField(int pageIndex, int objectNumber)
{
    if (m_selectedPage == pageIndex && m_selectedObject == objectNumber)
        return;
    m_selectedPage = pageIndex;
    m_selectedObject = objectNumber;
    if (m_session && m_session->isLoaded() && m_session->document()->isPdf())
        refreshProperties(core::forms::all(*m_session->document()));
}

void FormsPanel::refreshProperties(const QList<core::FormField> &fields)
{
    const core::FormField *selected = nullptr;
    for (const core::FormField &field : fields) {
        if (field.objectNumber == m_selectedObject && field.pageIndex == m_selectedPage)
            selected = &field;
    }
    if (!selected) { // Object numbers are unique; page is a tie-breaker only.
        for (const core::FormField &field : fields) {
            if (field.objectNumber == m_selectedObject)
                selected = &field;
        }
    }

    m_populatingProperties = true;
    if (!selected) {
        m_propertyHeading->setText(tr("Field properties"));
        m_maxLength->setValue(0);
        m_required->setChecked(false);
        m_readOnly->setChecked(false);
        m_editableCombo->setChecked(false);
        m_multiSelect->setChecked(false);
        m_maxLength->setEnabled(false);
        m_required->setEnabled(false);
        m_readOnly->setEnabled(false);
        m_editableCombo->setEnabled(false);
        m_multiSelect->setEnabled(false);
        m_populatingProperties = false;
        return;
    }

    m_propertyHeading->setText(tr("Field properties: %1").arg(captionFor(*selected)));
    // Only the properties the field's kind supports are enabled: a length
    // limit means nothing on a checkbox, and the choice flags belong to
    // their own kinds. Signature fields are left alone entirely - their
    // state is the signature's, not an authoring toggle.
    const bool authorable = selected->type != core::FieldType::Signature
        && selected->type != core::FieldType::PushButton
        && selected->type != core::FieldType::Unknown;
    m_maxLength->setValue(selected->maxLength);
    m_maxLength->setEnabled(selected->type == core::FieldType::Text);
    m_required->setChecked(selected->required);
    m_required->setEnabled(authorable);
    m_readOnly->setChecked(selected->readOnly);
    m_readOnly->setEnabled(authorable);
    m_editableCombo->setChecked(selected->editableCombo);
    m_editableCombo->setEnabled(selected->type == core::FieldType::ComboBox);
    m_multiSelect->setChecked(selected->multiSelect);
    m_multiSelect->setEnabled(selected->type == core::FieldType::ListBox);
    m_populatingProperties = false;
}

} // namespace sweet::ui
