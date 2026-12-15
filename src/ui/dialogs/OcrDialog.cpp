#include "ui/dialogs/OcrDialog.h"

#include "core/pdf/PdfExport.h"
#include "ui/theme/Theme.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QHash>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

namespace sweet::ui {

OcrDialog::OcrDialog(const QString &suggestedOutput, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Recognise text"));
    setModal(true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(14);

    auto *heading = new QLabel(tr("Recognise text (OCR)"), this);
    heading->setFont(themeFont(TextRole::Title));
    layout->addWidget(heading);

    auto *explain = new QLabel(tr("Every page is rendered, read by Tesseract, and written to a "
                                  "new PDF with an invisible text layer, so the result looks "
                                  "the same but can be searched, selected and copied."),
                               this);
    explain->setObjectName(QStringLiteral("SectionLabel"));
    explain->setWordWrap(true);
    layout->addWidget(explain);

    auto *form = new QFormLayout;
    form->setSpacing(8);

    m_language = new QComboBox(this);
    m_tessdataDir = core::exporter::defaultTessdataDir();
    const QStringList languages = core::exporter::installedOcrLanguages(m_tessdataDir);
    if (languages.isEmpty()) {
        m_language->addItem(tr("No languages installed"), QString());
        m_language->setEnabled(false);
    } else {
        // Tesseract codes mean little to most people; show the language name
        // for the common ones and keep the code beside it.
        static const QHash<QString, QString> names = {
            { QStringLiteral("eng"), tr("English") },   { QStringLiteral("deu"), tr("German") },
            { QStringLiteral("fra"), tr("French") },    { QStringLiteral("spa"), tr("Spanish") },
            { QStringLiteral("ita"), tr("Italian") },   { QStringLiteral("por"), tr("Portuguese") },
            { QStringLiteral("nld"), tr("Dutch") },     { QStringLiteral("rus"), tr("Russian") },
            { QStringLiteral("ara"), tr("Arabic") },    { QStringLiteral("hin"), tr("Hindi") },
            { QStringLiteral("ben"), tr("Bengali") },   { QStringLiteral("urd"), tr("Urdu") },
            { QStringLiteral("chi_sim"), tr("Chinese (simplified)") },
            { QStringLiteral("chi_tra"), tr("Chinese (traditional)") },
            { QStringLiteral("jpn"), tr("Japanese") },  { QStringLiteral("kor"), tr("Korean") },
            { QStringLiteral("tur"), tr("Turkish") },   { QStringLiteral("pol"), tr("Polish") },
            { QStringLiteral("ukr"), tr("Ukrainian") }, { QStringLiteral("vie"), tr("Vietnamese") },
            { QStringLiteral("tha"), tr("Thai") },      { QStringLiteral("ind"), tr("Indonesian") },
        };
        for (const QString &code : languages) {
            const QString name = names.value(code);
            m_language->addItem(name.isEmpty() ? code
                                               : tr("%1 (%2)").arg(name, code),
                                code);
        }
        const QSettings settings;
        int preferred = m_language->findData(
            settings.value(QStringLiteral("ocr/language"), QStringLiteral("eng")).toString());
        if (preferred < 0)
            preferred = m_language->findData(QStringLiteral("eng"));
        if (preferred >= 0)
            m_language->setCurrentIndex(preferred);
    }
    form->addRow(tr("Language:"), m_language);

    m_dpi = new QSpinBox(this);
    m_dpi->setRange(150, 600);
    m_dpi->setValue(qBound(150, QSettings().value(QStringLiteral("ocr/dpi"), 300).toInt(), 600));
    m_dpi->setSingleStep(50);
    m_dpi->setSuffix(tr(" dpi"));
    form->addRow(tr("Render at:"), m_dpi);

    auto *outputRow = new QHBoxLayout;
    m_output = new QLineEdit(suggestedOutput, this);
    outputRow->addWidget(m_output, 1);
    auto *browse = new QToolButton(this);
    browse->setIcon(icon(QStringLiteral("folder")));
    browse->setToolTip(tr("Choose where to save"));
    outputRow->addWidget(browse);
    form->addRow(tr("Save as:"), outputRow);

    layout->addLayout(form);

    m_hint = new QLabel(languages.isEmpty()
                            ? tr("No language data was found. Install a Tesseract language "
                                 "package, for example tesseract-ocr-eng, then reopen this "
                                 "dialog.")
                            : tr("300 dpi suits most scans. Higher settings are slower and "
                                 "rarely read better."),
                        this);
    m_hint->setObjectName(QStringLiteral("SectionLabel"));
    m_hint->setWordWrap(true);
    layout->addWidget(m_hint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Recognise"));
    buttons->button(QDialogButtonBox::Ok)->setEnabled(!languages.isEmpty());
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        QSettings settings;
        settings.setValue(QStringLiteral("ocr/language"), language());
        settings.setValue(QStringLiteral("ocr/dpi"), dpi());
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(browse, &QToolButton::clicked, this, &OcrDialog::chooseOutput);

    const QString baseHint = m_hint->text();
    const auto validate = [this, buttons, baseHint, hasLanguages = !languages.isEmpty()] {
        const QString path = outputPath();
        const QFileInfo info(path);
        QString problem;
        if (!hasLanguages)
            problem = baseHint;
        else if (path.isEmpty())
            problem = tr("Choose where to save the searchable PDF.");
        else if (!info.absoluteDir().exists())
            problem = tr("That folder does not exist.");
        else if (info.exists() && !info.isWritable())
            problem = tr("That file exists and is not writable.");
        buttons->button(QDialogButtonBox::Ok)->setEnabled(problem.isEmpty());
        m_hint->setText(!problem.isEmpty() ? problem
                        : info.exists()    ? tr("That file already exists and will be replaced.")
                                           : baseHint);
    };
    connect(m_output, &QLineEdit::textChanged, this, validate);
    validate();
}

void OcrDialog::chooseOutput()
{
    const QString chosen = QFileDialog::getSaveFileName(this, tr("Save searchable PDF"),
                                                        m_output->text(),
                                                        tr("PDF documents (*.pdf)"));
    if (!chosen.isEmpty())
        m_output->setText(chosen);
}

QString OcrDialog::language() const
{
    return m_language->currentData().toString().isEmpty() ? m_language->currentText()
                                                          : m_language->currentData().toString();
}

QString OcrDialog::outputPath() const
{
    QString path = m_output->text().trimmed();
    if (!path.isEmpty() && !path.endsWith(QStringLiteral(".pdf"), Qt::CaseInsensitive))
        path += QStringLiteral(".pdf");
    return path;
}

QString OcrDialog::tessdataDir() const
{
    return m_tessdataDir;
}

int OcrDialog::dpi() const
{
    return m_dpi->value();
}

} // namespace sweet::ui
