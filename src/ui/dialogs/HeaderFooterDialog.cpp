#include "ui/dialogs/HeaderFooterDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QVBoxLayout>

namespace sweet::ui {

HeaderFooterDialog::HeaderFooterDialog(int pageCount, int currentPage, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Header and footer"));
    setMinimumWidth(380);

    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    const QSettings settings;
    m_header = new QLineEdit(settings.value(QStringLiteral("headerFooter/header")).toString(), this);
    m_header->setPlaceholderText(tr("Optional"));
    form->addRow(tr("Header"), m_header);
    m_footer = new QLineEdit(settings.value(QStringLiteral("headerFooter/footer")).toString(), this);
    m_footer->setPlaceholderText(tr("Optional"));
    form->addRow(tr("Footer"), m_footer);

    m_numbers = new QCheckBox(tr("Add page numbers"), this);
    m_numbers->setChecked(settings.value(QStringLiteral("headerFooter/numbers"), true).toBool());
    form->addRow(QString(), m_numbers);

    m_bates = new QCheckBox(tr("Bates number"), this);
    form->addRow(QString(), m_bates);
    m_batesPrefix =
        new QLineEdit(settings.value(QStringLiteral("headerFooter/batesPrefix")).toString(), this);
    m_batesPrefix->setPlaceholderText(tr("ACME"));
    form->addRow(tr("Bates prefix"), m_batesPrefix);
    m_batesStart = new QSpinBox(this);
    m_batesStart->setRange(0, 9999999);
    m_batesStart->setValue(1);
    form->addRow(tr("Bates start"), m_batesStart);
    m_batesDigits = new QSpinBox(this);
    m_batesDigits->setRange(1, 10);
    m_batesDigits->setValue(6);
    form->addRow(tr("Bates digits"), m_batesDigits);

    m_fontSize = new QSpinBox(this);
    m_fontSize->setRange(8, 36);
    m_fontSize->setValue(
        qBound(8, settings.value(QStringLiteral("headerFooter/fontSize"), 10).toInt(), 36));
    m_fontSize->setSuffix(tr(" pt"));
    form->addRow(tr("Size"), m_fontSize);

    m_scope = new QComboBox(this);
    m_scope->addItem(tr("All %n page(s)", nullptr, pageCount), true);
    m_scope->addItem(tr("Current page (%1)").arg(currentPage + 1), false);
    form->addRow(tr("Pages"), m_scope);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        QSettings saved;
        saved.setValue(QStringLiteral("headerFooter/header"), headerText());
        saved.setValue(QStringLiteral("headerFooter/footer"), footerText());
        saved.setValue(QStringLiteral("headerFooter/numbers"), pageNumbers());
        saved.setValue(QStringLiteral("headerFooter/batesPrefix"), batesPrefix());
        saved.setValue(QStringLiteral("headerFooter/fontSize"), fontSize());
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *column = new QVBoxLayout(this);
    column->addLayout(form);
    auto *hint = new QLabel(tr("Use {n} for the page number and {total} for the page count."), this);
    hint->setWordWrap(true);
    column->addWidget(hint);
    auto *preview = new QLabel(this);
    preview->setObjectName(QStringLiteral("SectionLabel"));
    preview->setWordWrap(true);
    column->addWidget(preview);
    column->addWidget(buttons);

    const auto refresh = [this, buttons, preview, pageCount] {
        const bool bates = m_bates->isChecked();
        m_batesPrefix->setEnabled(bates);
        m_batesStart->setEnabled(bates);
        m_batesDigits->setEnabled(bates);
        const bool anything = !headerText().isEmpty() || !footerText().isEmpty() || pageNumbers()
            || bates;
        buttons->button(QDialogButtonBox::Ok)->setEnabled(anything);
        const auto expand = [pageCount](QString text) {
            return text.replace(QStringLiteral("{n}"), QStringLiteral("1"))
                .replace(QStringLiteral("{total}"), QString::number(qMax(1, pageCount)));
        };
        QStringList lines;
        if (!headerText().isEmpty())
            lines << tr("Header: %1").arg(expand(headerText()));
        QString footer = expand(footerText());
        if (pageNumbers())
            footer = footer.isEmpty() ? tr("Page 1 of %1").arg(qMax(1, pageCount))
                                      : footer + QStringLiteral("  ")
                                            + tr("Page 1 of %1").arg(qMax(1, pageCount));
        if (bates) {
            const QString stamp = batesPrefix()
                + QStringLiteral("%1").arg(batesStart(), batesDigits(), 10, QChar(u'0'));
            footer = footer.isEmpty() ? stamp : footer + QStringLiteral("  ") + stamp;
        }
        if (!footer.isEmpty())
            lines << tr("Footer: %1").arg(footer);
        preview->setText(anything ? lines.join(QStringLiteral("\n"))
                                  : tr("Add a header, a footer, page numbers or a Bates number."));
    };
    connect(m_header, &QLineEdit::textChanged, this, refresh);
    connect(m_footer, &QLineEdit::textChanged, this, refresh);
    connect(m_numbers, &QCheckBox::toggled, this, refresh);
    connect(m_bates, &QCheckBox::toggled, this, refresh);
    connect(m_batesPrefix, &QLineEdit::textChanged, this, refresh);
    connect(m_batesStart, &QSpinBox::valueChanged, this, refresh);
    connect(m_batesDigits, &QSpinBox::valueChanged, this, refresh);
    refresh();
}

QString HeaderFooterDialog::headerText() const
{
    return m_header->text().trimmed();
}

QString HeaderFooterDialog::footerText() const
{
    return m_footer->text().trimmed();
}

bool HeaderFooterDialog::pageNumbers() const
{
    return m_numbers->isChecked();
}

bool HeaderFooterDialog::batesNumbers() const
{
    return m_bates->isChecked();
}

QString HeaderFooterDialog::batesPrefix() const
{
    return m_batesPrefix->text().trimmed();
}

int HeaderFooterDialog::batesStart() const
{
    return m_batesStart->value();
}

int HeaderFooterDialog::batesDigits() const
{
    return m_batesDigits->value();
}

int HeaderFooterDialog::fontSize() const
{
    return m_fontSize->value();
}

bool HeaderFooterDialog::allPages() const
{
    return m_scope->currentData().toBool();
}

} // namespace sweet::ui
