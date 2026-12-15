#include "ui/panels/PropertiesPanel.h"

#include "core/pdf/PdfAnnotations.h"
#include "core/pdf/PdfDocument.h"
#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QClipboard>
#include <QColorDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <QXmlStreamReader>

#include <algorithm>

namespace sweet::ui {
namespace {

QLabel *sectionLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text.toUpper(), parent);
    label->setObjectName(QStringLiteral("SectionLabel"));
    return label;
}

QString orDash(const QString &value)
{
    return value.trimmed().isEmpty() ? QStringLiteral("—") : value;
}

QString humanPdfDate(const QString &raw)
{
    QString body = raw.trimmed();
    if (body.startsWith(QLatin1String("D:")))
        body = body.mid(2);

    QString digits;
    for (const QChar character : body) {
        if (!character.isDigit())
            break;
        digits += character;
    }
    if (digits.size() < 8)
        return raw.trimmed().isEmpty() ? QStringLiteral("—") : raw;

    const QDate date(digits.mid(0, 4).toInt(), digits.mid(4, 2).toInt(), digits.mid(6, 2).toInt());
    if (!date.isValid())
        return raw;
    if (digits.size() >= 12) {
        const QTime time(digits.mid(8, 2).toInt(), digits.mid(10, 2).toInt(),
                         digits.size() >= 14 ? digits.mid(12, 2).toInt() : 0);
        if (time.isValid())
            return QLocale::system().toString(QDateTime(date, time), QLocale::ShortFormat);
    }
    return QLocale::system().toString(date, QLocale::ShortFormat);
}

QString paperName(const QSizeF &points)
{
    if (points.isEmpty())
        return QStringLiteral("—");

    const struct {
        const char *name;
        qreal width;
        qreal height;
    } papers[] = {
        { "A3", 841.89, 1190.55 }, { "A4", 595.28, 841.89 }, { "A5", 419.53, 595.28 },
        { "Letter", 612.0, 792.0 }, { "Legal", 612.0, 1008.0 }, { "Tabloid", 792.0, 1224.0 },
        { "Executive", 522.0, 756.0 }, { "A0", 2383.94, 3370.39 }, { "A1", 1683.78, 2383.94 },
        { "A2", 1190.55, 1683.78 },   { "A6", 297.64, 419.53 },   { "B4", 708.66, 1000.63 },
        { "B5", 498.9, 708.66 },
    };

    const qreal width = points.width();
    const qreal height = points.height();
    for (const auto &paper : papers) {
        const bool portrait = qAbs(width - paper.width) < 6.0 && qAbs(height - paper.height) < 6.0;
        const bool landscape = qAbs(width - paper.height) < 6.0 && qAbs(height - paper.width) < 6.0;
        if (portrait)
            return QObject::tr("%1, portrait").arg(QString::fromLatin1(paper.name));
        if (landscape)
            return QObject::tr("%1, landscape").arg(QString::fromLatin1(paper.name));
    }
    return QObject::tr("Custom");
}

QString millimetres(const QSizeF &points)
{
    if (points.isEmpty())
        return QStringLiteral("—");
    constexpr qreal millimetresPerPoint = 25.4 / 72.0;
    return QStringLiteral("%1 × %2 mm (%3 × %4 in)")
        .arg(QString::number(points.width() * millimetresPerPoint, 'f', 1),
             QString::number(points.height() * millimetresPerPoint, 'f', 1),
             QString::number(points.width() / 72.0, 'f', 2),
             QString::number(points.height() / 72.0, 'f', 2));
}

QString pointsLabel(const QSizeF &points)
{
    if (points.isEmpty())
        return QStringLiteral("—");
    return QStringLiteral("%1 × %2 pt")
        .arg(QString::number(points.width(), 'f', 1), QString::number(points.height(), 'f', 1));
}

void setPermission(QLabel *label, bool allowed)
{
    label->setObjectName(allowed ? QStringLiteral("PermOn") : QStringLiteral("PermOff"));
    label->setText(allowed ? QObject::tr("Allowed") : QObject::tr("Blocked"));
    label->style()->unpolish(label);
    label->style()->polish(label);
}

QPixmap colorWell(const QColor &color)
{
    QPixmap pixmap(QSize(18, 18) * 2);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(QPen(themePalette().borderStrong, 1));
    painter.setBrush(color);
    painter.drawRoundedRect(QRectF(1, 1, 16, 16), 3, 3);
    return pixmap;
}

QScrollArea *scrolling(QWidget *body, QWidget *parent)
{
    auto *scroll = new QScrollArea(parent);
    scroll->setWidgetResizable(true);
    scroll->setWidget(body);
    return scroll;
}

QFormLayout *makeForm()
{
    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setFormAlignment(Qt::AlignTop);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(7);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    return form;
}

QLabel *addValue(QFormLayout *form, QWidget *parent, const QString &caption)
{
    auto *label = new QLabel(caption, parent);
    label->setObjectName(QStringLiteral("FieldCaption"));
    auto *value = new QLabel(QStringLiteral("—"), parent);
    value->setObjectName(QStringLiteral("FieldValue"));
    value->setWordWrap(true);
    value->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(label, value);
    return value;
}

QLineEdit *addEditor(QFormLayout *form, QWidget *parent, const QString &caption)
{
    auto *label = new QLabel(caption, parent);
    label->setObjectName(QStringLiteral("FieldCaption"));
    auto *editor = new QLineEdit(parent);
    editor->setClearButtonEnabled(true);
    form->addRow(label, editor);
    return editor;
}

} // namespace

PropertiesPanel::PropertiesPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("PropertiesPanel"));

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("PanelHeader"));
    header->setFixedHeight(28);
    auto *headerLayout = new QVBoxLayout(header);
    headerLayout->setContentsMargins(12, 0, 12, 0);
    auto *title = new QLabel(tr("Properties"), header);
    title->setObjectName(QStringLiteral("PanelTitle"));
    headerLayout->addWidget(title);
    outer->addWidget(header);

    auto *tabBar = new QWidget(this);
    tabBar->setObjectName(QStringLiteral("PanelHeader"));
    auto *tabs = new QHBoxLayout(tabBar);
    tabs->setContentsMargins(6, 0, 6, 0);
    tabs->setSpacing(0);
    auto *group = new QButtonGroup(this);
    group->setExclusive(true);

    const QStringList names = { tr("File"), tr("Page"), tr("Selection") };
    for (int index = 0; index < names.size(); ++index) {
        auto *tab = new QToolButton(tabBar);
        tab->setObjectName(QStringLiteral("InspectorTab"));
        tab->setText(names.at(index));
        tab->setCheckable(true);
        tab->setAutoRaise(true);
        tab->setToolButtonStyle(Qt::ToolButtonTextOnly);
        tab->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        tab->setFocusPolicy(Qt::TabFocus);
        group->addButton(tab, index);
        tabs->addWidget(tab);
        m_tabs.append(tab);
    }
    m_tabs.first()->setChecked(true);
    connect(group, &QButtonGroup::idClicked, this,
            [this](int id) { showPane(static_cast<Pane>(id)); });
    outer->addWidget(tabBar);

    m_panes = new QStackedWidget(this);
    outer->addWidget(m_panes, 1);

    // --- File --------------------------------------------------------------
    auto *fileBody = new QWidget(m_panes);
    auto *fileColumn = new QVBoxLayout(fileBody);
    fileColumn->setContentsMargins(12, 12, 12, 16);
    fileColumn->setSpacing(8);

    fileColumn->addWidget(sectionLabel(tr("File"), fileBody));
    auto *fileForm = makeForm();
    fileColumn->addLayout(fileForm);
    m_fileName = addValue(fileForm, fileBody, tr("Name"));
    m_location = addValue(fileForm, fileBody, tr("Location"));
    m_fileSize = addValue(fileForm, fileBody, tr("Size"));
    m_format = addValue(fileForm, fileBody, tr("Format"));
    m_pageCount = addValue(fileForm, fileBody, tr("Pages"));
    m_saved = addValue(fileForm, fileBody, tr("Status"));

    fileColumn->addWidget(sectionLabel(tr("Description"), fileBody));
    auto *hint = new QLabel(
        tr("Title, author, subject and keywords are stored in the PDF and saved with the file."),
        fileBody);
    hint->setObjectName(QStringLiteral("InspectorHint"));
    hint->setWordWrap(true);
    fileColumn->addWidget(hint);

    m_metaEditors = new QWidget(fileBody);
    auto *metaForm = makeForm();
    auto *metaLayout = new QVBoxLayout(m_metaEditors);
    metaLayout->setContentsMargins(0, 0, 0, 0);
    metaLayout->addLayout(metaForm);
    m_title = addEditor(metaForm, m_metaEditors, tr("Title"));
    m_author = addEditor(metaForm, m_metaEditors, tr("Author"));
    m_subject = addEditor(metaForm, m_metaEditors, tr("Subject"));
    m_keywords = addEditor(metaForm, m_metaEditors, tr("Keywords"));
    m_keywords->setPlaceholderText(tr("Comma-separated"));
    fileColumn->addWidget(m_metaEditors);

    auto *readForm = makeForm();
    fileColumn->addLayout(readForm);
    m_creator = addValue(readForm, fileBody, tr("Creator"));
    m_producer = addValue(readForm, fileBody, tr("Producer"));
    m_created = addValue(readForm, fileBody, tr("Created"));
    m_modified = addValue(readForm, fileBody, tr("Modified"));

    m_metaStatus = new QLabel(fileBody);
    m_metaStatus->setObjectName(QStringLiteral("PropStatus"));
    m_metaStatus->setWordWrap(true);
    fileColumn->addWidget(m_metaStatus);

    fileColumn->addWidget(sectionLabel(tr("Security"), fileBody));
    auto *securityForm = makeForm();
    fileColumn->addLayout(securityForm);
    m_encryption = addValue(securityForm, fileBody, tr("Encryption"));
    m_permPrint = addValue(securityForm, fileBody, tr("Print"));
    m_permEdit = addValue(securityForm, fileBody, tr("Edit"));
    m_permCopy = addValue(securityForm, fileBody, tr("Copy text"));
    m_permComment = addValue(securityForm, fileBody, tr("Comment"));
    m_permForm = addValue(securityForm, fileBody, tr("Fill forms"));
    m_permAssemble = addValue(securityForm, fileBody, tr("Assemble"));
    auto *copyPath = new QPushButton(tr("Copy file path"), fileBody);
    copyPath->setIcon(icon(QStringLiteral("copy")));
    connect(copyPath, &QPushButton::clicked, this, [this] {
        if (m_session && m_session->document() && !m_session->document()->filePath().isEmpty()) {
            QApplication::clipboard()->setText(m_session->document()->filePath());
            m_metaStatus->setText(tr("File path copied."));
        }
    });
    fileColumn->addWidget(copyPath);

    fileColumn->addWidget(sectionLabel(tr("Contents"), fileBody));
    auto *contentsHint = new QLabel(
        tr("A preflight look inside the file: fonts, images, comments, forms and anything "
           "that runs when the file opens."),
        fileBody);
    contentsHint->setObjectName(QStringLiteral("InspectorHint"));
    contentsHint->setWordWrap(true);
    fileColumn->addWidget(contentsHint);
    m_inspect = new QPushButton(tr("Inspect contents"), fileBody);
    m_inspect->setIcon(icon(QStringLiteral("stats")));
    m_inspect->setAccessibleName(tr("Inspect document contents"));
    connect(m_inspect, &QPushButton::clicked, this, &PropertiesPanel::inspectContents);
    fileColumn->addWidget(m_inspect);
    auto *statsForm = makeForm();
    fileColumn->addLayout(statsForm);
    m_statAnnotations = addValue(statsForm, fileBody, tr("Comments"));
    m_statForms = addValue(statsForm, fileBody, tr("Form fields"));
    m_statFiles = addValue(statsForm, fileBody, tr("Attachments"));
    m_statLayers = addValue(statsForm, fileBody, tr("Layers"));
    m_statImages = addValue(statsForm, fileBody, tr("Images"));
    m_statFonts = addValue(statsForm, fileBody, tr("Fonts"));
    m_statSizes = addValue(statsForm, fileBody, tr("Page sizes"));
    m_statOutline = addValue(statsForm, fileBody, tr("Bookmarks"));
    m_statJavaScript = addValue(statsForm, fileBody, tr("Scripts"));
    m_statStatus = new QLabel(fileBody);
    m_statStatus->setObjectName(QStringLiteral("PropStatus"));
    m_statStatus->setWordWrap(true);
    fileColumn->addWidget(m_statStatus);

    fileColumn->addWidget(sectionLabel(tr("Opening view"), fileBody));
    auto *prefsHint = new QLabel(
        tr("How this PDF asks viewers to open it. Saved in the file; applies next time "
           "it is opened, here or anywhere else."),
        fileBody);
    prefsHint->setObjectName(QStringLiteral("InspectorHint"));
    prefsHint->setWordWrap(true);
    fileColumn->addWidget(prefsHint);
    m_viewerPrefs = new QWidget(fileBody);
    auto *prefsColumn = new QVBoxLayout(m_viewerPrefs);
    prefsColumn->setContentsMargins(0, 0, 0, 0);
    prefsColumn->setSpacing(6);
    auto *prefsForm = makeForm();
    prefsColumn->addLayout(prefsForm);
    const auto addCombo = [this, prefsForm](const QString &caption,
                                            const QStringList &choices) {
        auto *label = new QLabel(caption, m_viewerPrefs);
        label->setObjectName(QStringLiteral("FieldCaption"));
        auto *combo = new QComboBox(m_viewerPrefs);
        combo->setAccessibleName(caption);
        for (int index = 0; index < choices.size(); ++index)
            combo->addItem(choices.at(index), index);
        prefsForm->addRow(label, combo);
        return combo;
    };
    m_prefPageMode = addCombo(tr("Side panel"),
                              { tr("None"), tr("Bookmarks"), tr("Page thumbnails"),
                                tr("Full screen"), tr("Layers"), tr("Attachments") });
    m_prefPageLayout = addCombo(tr("Page layout"),
                                { tr("Single page"), tr("Continuous"), tr("Two columns, odd left"),
                                  tr("Two columns, odd right"), tr("Two pages, odd left"),
                                  tr("Two pages, odd right") });
    const auto addCheck = [this, prefsColumn](const QString &text) {
        auto *box = new QCheckBox(text, m_viewerPrefs);
        prefsColumn->addWidget(box);
        return box;
    };
    m_prefDocTitle = addCheck(tr("Show document title instead of file name"));
    m_prefHideToolbar = addCheck(tr("Hide toolbars when opened"));
    m_prefHideMenuBar = addCheck(tr("Hide menu bar when opened"));
    m_prefFitWindow = addCheck(tr("Fit window to first page"));
    m_prefCenterWindow = addCheck(tr("Centre window on screen"));
    m_prefApply = new QPushButton(tr("Apply opening view"), m_viewerPrefs);
    m_prefApply->setIcon(icon(QStringLiteral("check")));
    connect(m_prefApply, &QPushButton::clicked, this,
            &PropertiesPanel::applyViewerPreferences);
    prefsColumn->addWidget(m_prefApply);
    fileColumn->addWidget(m_viewerPrefs);
    m_prefStatus = new QLabel(fileBody);
    m_prefStatus->setObjectName(QStringLiteral("PropStatus"));
    m_prefStatus->setWordWrap(true);
    fileColumn->addWidget(m_prefStatus);

    fileColumn->addWidget(sectionLabel(tr("XMP metadata"), fileBody));
    m_xmpState = new QLabel(fileBody);
    m_xmpState->setObjectName(QStringLiteral("InspectorHint"));
    m_xmpState->setWordWrap(true);
    fileColumn->addWidget(m_xmpState);
    auto *xmpButtons = new QHBoxLayout;
    m_xmpEdit = new QPushButton(tr("View / edit XMP…"), fileBody);
    m_xmpEdit->setIcon(icon(QStringLiteral("edit-text")));
    connect(m_xmpEdit, &QPushButton::clicked, this, &PropertiesPanel::editXmp);
    xmpButtons->addWidget(m_xmpEdit);
    m_xmpRemove = new QPushButton(tr("Remove XMP"), fileBody);
    m_xmpRemove->setIcon(icon(QStringLiteral("trash")));
    connect(m_xmpRemove, &QPushButton::clicked, this, [this] {
        if (!m_session || !m_session->document() || !m_session->document()->isPdf())
            return;
        const auto answer = QMessageBox::question(
            this, tr("Remove XMP metadata"),
            tr("Remove the XMP metadata packet from this PDF? Title, author and the other "
               "description fields stay. You can undo this."),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes)
            return;
        QString error;
        const bool ok = m_session->applyStructuralEdit(
            tr("Remove XMP metadata"),
            [](core::PdfDocument &document) { document.setXmpMetadata({}); }, &error);
        m_prefStatus->setText(ok ? tr("XMP metadata removed.") : error);
        refresh();
    });
    xmpButtons->addWidget(m_xmpRemove);
    fileColumn->addLayout(xmpButtons);
    fileColumn->addStretch(1);
    m_panes->addWidget(scrolling(fileBody, m_panes));

    for (QLineEdit *editor : { m_title, m_author, m_subject, m_keywords }) {
        connect(editor, &QLineEdit::editingFinished, this, &PropertiesPanel::commitMetadata);
    }

    // --- Page --------------------------------------------------------------
    auto *pageBody = new QWidget(m_panes);
    auto *pageColumn = new QVBoxLayout(pageBody);
    pageColumn->setContentsMargins(12, 12, 12, 16);
    pageColumn->setSpacing(8);
    pageColumn->addWidget(sectionLabel(tr("Current page"), pageBody));
    auto *pageForm = makeForm();
    pageColumn->addLayout(pageForm);
    m_pageNumber = addValue(pageForm, pageBody, tr("Page"));
    m_paper = addValue(pageForm, pageBody, tr("Paper"));
    m_pageMillimetres = addValue(pageForm, pageBody, tr("Size"));
    m_pagePoints = addValue(pageForm, pageBody, tr("Points"));
    m_pageRotation = addValue(pageForm, pageBody, tr("Page rotation"));
    m_viewRotation = addValue(pageForm, pageBody, tr("View rotation"));
    auto *pageHint = new QLabel(
        tr("Page rotation is saved in the file. View rotation only changes how this window shows it."),
        pageBody);
    pageHint->setObjectName(QStringLiteral("InspectorHint"));
    pageHint->setWordWrap(true);
    pageColumn->addWidget(pageHint);

    pageColumn->addWidget(sectionLabel(tr("Images on this page"), pageBody));
    auto *imagesHint = new QLabel(
        tr("Pictures embedded in this page, at the size stored in the file. "
           "Save one out as a PNG."),
        pageBody);
    imagesHint->setObjectName(QStringLiteral("InspectorHint"));
    imagesHint->setWordWrap(true);
    pageColumn->addWidget(imagesHint);
    m_imagesLoad = new QPushButton(tr("Show images"), pageBody);
    m_imagesLoad->setIcon(icon(QStringLiteral("image")));
    m_imagesLoad->setAccessibleName(tr("Show images on this page"));
    connect(m_imagesLoad, &QPushButton::clicked, this, &PropertiesPanel::loadPageImages);
    pageColumn->addWidget(m_imagesLoad);
    m_images = new QListWidget(pageBody);
    m_images->setAccessibleName(tr("Images on this page"));
    m_images->setIconSize(QSize(48, 48));
    m_images->setMinimumHeight(120);
    m_images->setVisible(false);
    pageColumn->addWidget(m_images);
    auto *imageButtons = new QHBoxLayout;
    m_imageSave = new QPushButton(tr("Save image…"), pageBody);
    m_imageSave->setIcon(icon(QStringLiteral("download")));
    m_imageSave->setEnabled(false);
    connect(m_imageSave, &QPushButton::clicked, this, [this] { savePageImage(false); });
    imageButtons->addWidget(m_imageSave);
    m_imagesSaveAll = new QPushButton(tr("Save all…"), pageBody);
    m_imagesSaveAll->setIcon(icon(QStringLiteral("download")));
    m_imagesSaveAll->setEnabled(false);
    connect(m_imagesSaveAll, &QPushButton::clicked, this, [this] { savePageImage(true); });
    imageButtons->addWidget(m_imagesSaveAll);
    pageColumn->addLayout(imageButtons);
    connect(m_images, &QListWidget::currentRowChanged, this, [this](int row) {
        const bool usable = row >= 0 && row < m_pageImages.size()
            && !m_pageImages.at(row).image.isNull();
        m_imageSave->setEnabled(usable);
    });
    m_imagesStatus = new QLabel(pageBody);
    m_imagesStatus->setObjectName(QStringLiteral("PropStatus"));
    m_imagesStatus->setWordWrap(true);
    pageColumn->addWidget(m_imagesStatus);
    pageColumn->addStretch(1);
    m_panes->addWidget(scrolling(pageBody, m_panes));

    // --- Selection ---------------------------------------------------------
    auto *selectionBody = new QWidget(m_panes);
    auto *selectionColumn = new QVBoxLayout(selectionBody);
    selectionColumn->setContentsMargins(12, 12, 12, 16);
    selectionColumn->setSpacing(8);

    m_selectionEmpty = new QLabel(
        tr("Nothing is selected.\n\nClick a comment, shape, stamp or text box. "
           "Its colour, opacity and note show up here."),
        selectionBody);
    m_selectionEmpty->setObjectName(QStringLiteral("InspectorHint"));
    m_selectionEmpty->setWordWrap(true);
    selectionColumn->addWidget(m_selectionEmpty);

    m_selectionBody = new QWidget(selectionBody);
    auto *selColumn = new QVBoxLayout(m_selectionBody);
    selColumn->setContentsMargins(0, 0, 0, 0);
    selColumn->setSpacing(8);
    selColumn->addWidget(sectionLabel(tr("General"), m_selectionBody));
    auto *general = makeForm();
    selColumn->addLayout(general);
    m_selType = addValue(general, m_selectionBody, tr("Type"));
    m_selPage = addValue(general, m_selectionBody, tr("Page"));
    m_selAuthor = addValue(general, m_selectionBody, tr("Author"));
    m_selModified = addValue(general, m_selectionBody, tr("Modified"));
    m_selExtra = addValue(general, m_selectionBody, tr("Detail"));

    selColumn->addWidget(sectionLabel(tr("Appearance"), m_selectionBody));
    auto *appearance = new QHBoxLayout;
    appearance->setSpacing(8);
    auto *colorCaption = new QLabel(tr("Colour"), m_selectionBody);
    colorCaption->setObjectName(QStringLiteral("FieldCaption"));
    appearance->addWidget(colorCaption);
    m_selColor = new QToolButton(m_selectionBody);
    m_selColor->setObjectName(QStringLiteral("ColourSwatch"));
    m_selColor->setAutoRaise(true);
    m_selColor->setToolTip(tr("Change colour"));
    m_selColor->setIconSize(QSize(18, 18));
    connect(m_selColor, &QToolButton::clicked, this, [this] {
        if (!m_session)
            return;
        const int page = m_session->selectedAnnotationPage();
        const int object = m_session->selectedAnnotation();
        core::Annotation current;
        bool found = false;
        for (const core::Annotation &annotation : m_session->annotationsOnPage(page)) {
            if (annotation.objectNumber == object) {
                current = annotation;
                found = true;
                break;
            }
        }
        if (!found || !current.editable)
            return;
        const QColor chosen = QColorDialog::getColor(current.color, this, tr("Colour"));
        if (!chosen.isValid())
            return;
        m_session->modifyAnnotation(current, chosen, current.opacity, current.contents);
    });
    appearance->addWidget(m_selColor);
    appearance->addStretch(1);
    selColumn->addLayout(appearance);

    auto *opacityRow = new QHBoxLayout;
    auto *opacityCaption = new QLabel(tr("Opacity"), m_selectionBody);
    opacityCaption->setObjectName(QStringLiteral("FieldCaption"));
    opacityRow->addWidget(opacityCaption, 1);
    m_selOpacityValue = new QLabel(m_selectionBody);
    m_selOpacityValue->setObjectName(QStringLiteral("FieldValue"));
    opacityRow->addWidget(m_selOpacityValue);
    selColumn->addLayout(opacityRow);
    m_selOpacity = new QSlider(Qt::Horizontal, m_selectionBody);
    m_selOpacity->setRange(5, 100);
    connect(m_selOpacity, &QSlider::valueChanged, this, [this](int value) {
        m_selOpacityValue->setText(tr("%1%").arg(value));
    });
    connect(m_selOpacity, &QSlider::sliderReleased, this, &PropertiesPanel::commitSelection);
    // Keyboard adjustment never emits sliderReleased.
    connect(m_selOpacity, &QSlider::valueChanged, this, [this](int) {
        if (!m_selOpacity->isSliderDown())
            commitSelection();
    });
    selColumn->addWidget(m_selOpacity);

    auto *borderForm = makeForm();
    selColumn->addLayout(borderForm);
    m_selBorder = addValue(borderForm, m_selectionBody, tr("Border"));

    // Print/hidden are the annotation /F flags; toggling either is one
    // undoable session edit, and refresh() re-reads them from the document.
    m_selPrint = new QCheckBox(tr("Print"), m_selectionBody);
    m_selPrint->setAccessibleName(tr("Print annotation with the page"));
    m_selPrint->setToolTip(tr("Print this annotation with the page"));
    selColumn->addWidget(m_selPrint);
    m_selHidden = new QCheckBox(tr("Hidden"), m_selectionBody);
    m_selHidden->setAccessibleName(tr("Hide annotation on screen and in print"));
    m_selHidden->setToolTip(tr("Hide this annotation on screen and in print"));
    selColumn->addWidget(m_selHidden);
    const auto commitFlags = [this] {
        if (m_writing || !m_session || m_session->selectedAnnotation() == 0)
            return;
        m_writing = true;
        const bool changed = m_session->setAnnotationFlags(
            m_session->selectedAnnotationPage(), m_session->selectedAnnotation(),
            m_selPrint->isChecked(), m_selHidden->isChecked());
        m_writing = false;
        if (!changed)
            refresh(); // Refused (read-only kind): put the ticks back.
    };
    connect(m_selPrint, &QCheckBox::toggled, this, commitFlags);
    connect(m_selHidden, &QCheckBox::toggled, this, commitFlags);

    auto *placeCaption = new QLabel(tr("POSITION (PT)"), m_selectionBody);
    placeCaption->setObjectName(QStringLiteral("SectionLabel"));
    selColumn->addWidget(placeCaption);
    auto *place = new QGridLayout;
    place->setHorizontalSpacing(8);
    place->setVerticalSpacing(4);
    const auto spin = [this](QDoubleSpinBox **target) {
        auto *box = new QDoubleSpinBox(m_selectionBody);
        box->setRange(-2000, 20000);
        box->setKeyboardTracking(false);
        box->setDecimals(1);
        box->setSuffix(QStringLiteral(" pt"));
        *target = box;
        return box;
    };
    auto *xCaption = new QLabel(tr("X"), m_selectionBody);
    xCaption->setObjectName(QStringLiteral("FieldCaption"));
    auto *yCaption = new QLabel(tr("Y"), m_selectionBody);
    yCaption->setObjectName(QStringLiteral("FieldCaption"));
    auto *wCaption = new QLabel(tr("W"), m_selectionBody);
    wCaption->setObjectName(QStringLiteral("FieldCaption"));
    auto *hCaption = new QLabel(tr("H"), m_selectionBody);
    hCaption->setObjectName(QStringLiteral("FieldCaption"));
    place->addWidget(xCaption, 0, 0);
    place->addWidget(spin(&m_selX), 0, 1);
    place->addWidget(yCaption, 0, 2);
    place->addWidget(spin(&m_selY), 0, 3);
    place->addWidget(wCaption, 1, 0);
    place->addWidget(spin(&m_selW), 1, 1);
    place->addWidget(hCaption, 1, 2);
    place->addWidget(spin(&m_selH), 1, 3);
    m_selW->setRange(1, 20000);
    m_selH->setRange(1, 20000);
    selColumn->addLayout(place);
    const auto commitBox = [this] {
        if (!m_session || m_writing || m_selX->hasFocus() || m_selY->hasFocus() || m_selW->hasFocus()
            || m_selH->hasFocus()) {
            return;
        }
        const QRectF rect(m_selX->value(), m_selY->value(), m_selW->value(), m_selH->value());
        if (rect.width() < 1 || rect.height() < 1)
            return;
        m_session->setAnnotationRect(m_session->selectedAnnotationPage(),
                                     m_session->selectedAnnotation(), rect);
    };
    for (QDoubleSpinBox *box : { m_selX, m_selY, m_selW, m_selH })
        connect(box, &QDoubleSpinBox::editingFinished, this, commitBox);

    selColumn->addWidget(sectionLabel(tr("Note"), m_selectionBody));
    m_selContents = new QPlainTextEdit(m_selectionBody);
    m_selContents->setPlaceholderText(tr("Comment text"));
    m_selContents->setFixedHeight(88);
    m_selContents->installEventFilter(this);
    selColumn->addWidget(m_selContents);

    m_selReply = new QPushButton(tr("Reply"), m_selectionBody);
    m_selReply->setIcon(icon(QStringLiteral("comment")));
    connect(m_selReply, &QPushButton::clicked, this,
            [this] { Q_EMIT commandRequested(QStringLiteral("replyAnnotation")); });
    selColumn->addWidget(m_selReply);

    auto *duplicate = new QPushButton(tr("Duplicate"), m_selectionBody);
    duplicate->setIcon(icon(QStringLiteral("duplicate")));
    duplicate->setProperty("sweetToolIcon", QStringLiteral("duplicate"));
    connect(duplicate, &QPushButton::clicked, this,
            [this] { Q_EMIT commandRequested(QStringLiteral("duplicateSelection")); });
    selColumn->addWidget(duplicate);

    m_selDelete = new QPushButton(tr("Delete selection"), m_selectionBody);
    m_selDelete->setIcon(icon(QStringLiteral("trash")));
    connect(m_selDelete, &QPushButton::clicked, this,
            [this] { Q_EMIT commandRequested(QStringLiteral("deleteAnnotation")); });
    selColumn->addWidget(m_selDelete);

    m_selStatus = new QLabel(m_selectionBody);
    m_selStatus->setObjectName(QStringLiteral("PropStatus"));
    m_selStatus->setWordWrap(true);
    selColumn->addWidget(m_selStatus);
    selectionColumn->addWidget(m_selectionBody);
    selectionColumn->addStretch(1);
    m_panes->addWidget(scrolling(selectionBody, m_panes));

    connect(&Theme::instance(), &Theme::changed, this, [this] {
        m_selDelete->setIcon(icon(QStringLiteral("trash")));
        m_selReply->setIcon(icon(QStringLiteral("comment")));
        for (QPushButton *button : findChildren<QPushButton *>()) {
            const QString name = button->property("sweetToolIcon").toString();
            if (!name.isEmpty())
                button->setIcon(icon(name));
        }
        refresh();
    });

    refresh();
}

bool PropertiesPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_selContents && event->type() == QEvent::FocusOut)
        commitSelection();
    return QWidget::eventFilter(watched, event);
}

void PropertiesPanel::setValue(QLabel *label, const QString &text)
{
    label->setText(text.isEmpty() ? QStringLiteral("—") : text);
}

void PropertiesPanel::setEditor(QLineEdit *editor, const QString &text)
{
    if (editor->hasFocus())
        return;
    if (editor->text() == text)
        return;
    const QSignalBlocker blocker(editor);
    editor->setText(text);
}

void PropertiesPanel::showPane(Pane pane)
{
    m_panes->setCurrentIndex(static_cast<int>(pane));
    if (QToolButton *tab = m_tabs.value(static_cast<int>(pane))) {
        const QSignalBlocker blocker(tab);
        tab->setChecked(true);
    }
}

void PropertiesPanel::setSession(core::DocumentSession *session)
{
    if (m_session == session)
        return;

    if (m_session)
        m_session->disconnect(this);

    m_session = session;
    m_shownObject = 0;
    if (m_session) {
        connect(m_session, &core::DocumentSession::documentChanged, this, &PropertiesPanel::refresh);
        connect(m_session, &core::DocumentSession::currentPageChanged, this,
                &PropertiesPanel::refresh);
        connect(m_session, &core::DocumentSession::rotationChanged, this, &PropertiesPanel::refresh);
        connect(m_session, &core::DocumentSession::modifiedChanged, this, &PropertiesPanel::refresh);
        connect(m_session, &core::DocumentSession::annotationsChanged, this,
                &PropertiesPanel::refresh);
        connect(m_session, &core::DocumentSession::selectedAnnotationChanged, this,
                [this](int, int objectNumber) {
                    const bool becameSelected = m_shownObject == 0 && objectNumber != 0;
                    refresh();
                    if (becameSelected) {
                        showPane(Pane::Selection);
                        Q_EMIT revealRequested();
                    }
                });
    }
    refresh();
}

void PropertiesPanel::commitMetadata()
{
    if (m_writing || !m_session || !m_session->document() || !m_session->document()->isPdf())
        return;

    core::DocumentInfo info = m_session->document()->info();
    const QString title = m_title->text().trimmed();
    const QString author = m_author->text().trimmed();
    const QString subject = m_subject->text().trimmed();
    const QString keywords = m_keywords->text().trimmed();
    if (info.title == title && info.author == author && info.subject == subject
        && info.keywords == keywords) {
        return;
    }

    info.title = title;
    info.author = author;
    info.subject = subject;
    info.keywords = keywords;

    m_writing = true;
    QString error;
    const bool ok = m_session->setDocumentInfo(info, &error);
    m_writing = false;
    m_metaStatus->setText(ok ? QString() : error);
    if (!ok)
        refresh();
}

void PropertiesPanel::commitSelection()
{
    if (m_writing || !m_session || m_session->selectedAnnotation() == 0)
        return;

    const int page = m_session->selectedAnnotationPage();
    const int object = m_session->selectedAnnotation();
    for (const core::Annotation &annotation : m_session->annotationsOnPage(page)) {
        if (annotation.objectNumber != object)
            continue;
        if (!annotation.editable)
            return;
        const QString contents = m_selContents->toPlainText();
        const qreal opacity = m_selOpacity->value() / 100.0;
        if (annotation.contents == contents && qFuzzyCompare(annotation.opacity, opacity))
            return;
        m_writing = true;
        m_session->modifyAnnotation(annotation, annotation.color, opacity, contents);
        m_writing = false;
        return;
    }
}

void PropertiesPanel::inspectContents()
{
    const auto document = m_session ? m_session->document() : nullptr;
    if (!document)
        return;
    // stats() loads every page to count fonts, images and annotations, so it
    // runs only when asked rather than on every refresh.
    const core::DocumentStats stats = document->stats();
    m_statsDocument = document.get();
    setValue(m_statAnnotations, QString::number(stats.annotationCount));
    setValue(m_statForms, QString::number(stats.formFieldCount));
    setValue(m_statFiles, QString::number(stats.embeddedFileCount));
    setValue(m_statLayers, QString::number(stats.layerCount));
    setValue(m_statImages, QString::number(stats.imageCount));
    if (stats.fonts.isEmpty()) {
        setValue(m_statFonts, tr("None found"));
        m_statFonts->setToolTip(QString());
    } else {
        setValue(m_statFonts, tr("%n font(s): %1", nullptr, stats.fonts.size())
                                  .arg(stats.fonts.join(QStringLiteral(", "))));
        m_statFonts->setToolTip(stats.fonts.join(QLatin1Char('\n')));
    }
    QStringList sizes;
    for (const QSizeF &size : stats.pageSizes)
        sizes.append(tr("%1 (%2)").arg(paperName(size), millimetres(size)));
    setValue(m_statSizes,
             sizes.isEmpty() ? QStringLiteral("—") : sizes.join(QStringLiteral("; ")));
    setValue(m_statOutline, stats.hasOutline ? tr("Yes") : tr("No"));
    setValue(m_statJavaScript,
             stats.hasJavaScript ? tr("JavaScript or an open action is present") : tr("None"));
    m_statStatus->setText(document->isPdf()
                              ? tr("Counted just now. Inspect again after editing.")
                              : tr("This format is read-only, so only page sizes are counted."));
}

void PropertiesPanel::applyViewerPreferences()
{
    if (!m_session || !m_session->document() || !m_session->document()->isPdf())
        return;
    core::ViewerPreferences preferences;
    preferences.pageMode =
        static_cast<core::ViewerPreferences::PageMode>(m_prefPageMode->currentData().toInt());
    preferences.pageLayout = static_cast<core::ViewerPreferences::PageLayout>(
        m_prefPageLayout->currentData().toInt());
    preferences.displayDocTitle = m_prefDocTitle->isChecked();
    preferences.hideToolbar = m_prefHideToolbar->isChecked();
    preferences.hideMenuBar = m_prefHideMenuBar->isChecked();
    preferences.fitWindow = m_prefFitWindow->isChecked();
    preferences.centerWindow = m_prefCenterWindow->isChecked();
    const core::ViewerPreferences current = m_session->document()->viewerPreferences();
    if (preferences.pageMode == current.pageMode && preferences.pageLayout == current.pageLayout
        && preferences.displayDocTitle == current.displayDocTitle
        && preferences.hideToolbar == current.hideToolbar
        && preferences.hideMenuBar == current.hideMenuBar
        && preferences.fitWindow == current.fitWindow
        && preferences.centerWindow == current.centerWindow) {
        m_prefStatus->setText(tr("Opening view is already set that way."));
        return;
    }
    QString error;
    const bool ok = m_session->applyStructuralEdit(
        tr("Change opening view"),
        [preferences](core::PdfDocument &document) {
            document.setViewerPreferences(preferences);
        },
        &error);
    m_prefStatus->setText(ok ? tr("Opening view saved in the file. It applies next time the "
                                  "PDF is opened.")
                             : error);
    refresh();
}

void PropertiesPanel::editXmp()
{
    if (!m_session || !m_session->document() || !m_session->document()->isPdf())
        return;
    const QByteArray current = m_session->document()->xmpMetadata();

    QDialog dialog(this);
    dialog.setWindowTitle(tr("XMP metadata"));
    dialog.resize(560, 440);
    auto *column = new QVBoxLayout(&dialog);
    auto *hint = new QLabel(
        tr("The XMP packet stored in this PDF, as XML. Editing it by hand is for fixing "
           "metadata other tools wrote; the title and author above are the friendly way. "
           "Leave it empty to remove the packet."),
        &dialog);
    hint->setObjectName(QStringLiteral("InspectorHint"));
    hint->setWordWrap(true);
    column->addWidget(hint);
    auto *editor = new QPlainTextEdit(&dialog);
    editor->setAccessibleName(tr("XMP metadata XML"));
    editor->setPlainText(QString::fromUtf8(current));
    column->addWidget(editor, 1);
    auto *status = new QLabel(&dialog);
    status->setObjectName(QStringLiteral("PropStatus"));
    status->setWordWrap(true);
    column->addWidget(status);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel,
                                         &dialog);
    column->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [this, &dialog, editor, status] {
        const QByteArray bytes = editor->toPlainText().trimmed().toUtf8();
        if (!bytes.isEmpty()) {
            // Refuse broken XML here rather than writing a packet no other
            // tool can read back.
            QXmlStreamReader reader(bytes);
            while (!reader.atEnd())
                reader.readNext();
            if (reader.hasError()) {
                status->setText(tr("That is not well-formed XML (line %1): %2")
                                    .arg(reader.lineNumber())
                                    .arg(reader.errorString()));
                return;
            }
        }
        QString error;
        const bool ok = m_session->applyStructuralEdit(
            tr("Edit XMP metadata"),
            [bytes](core::PdfDocument &document) { document.setXmpMetadata(bytes); }, &error);
        if (!ok) {
            status->setText(error);
            return;
        }
        dialog.accept();
    });
    if (dialog.exec() == QDialog::Accepted) {
        m_prefStatus->setText(tr("XMP metadata saved in the file."));
        refresh();
    }
}

void PropertiesPanel::loadPageImages()
{
    const auto document = m_session ? m_session->document() : nullptr;
    if (!document)
        return;
    const int page = m_session->currentPage();
    // Decoding is capped: a page-sized scan is listed with its dimensions but
    // not held in memory just to show a thumbnail.
    m_pageImages = document->embeddedImages(page, 16'000'000);
    m_imagesDocument = document.get();
    m_imagesPage = page;
    m_images->clear();
    for (const core::EmbeddedImage &image : m_pageImages) {
        QString label = tr("%1 × %2 px").arg(image.width).arg(image.height);
        if (!image.colorSpace.isEmpty())
            label += QStringLiteral(" · ") + image.colorSpace;
        if (image.bitsPerComponent > 0)
            label += tr(" · %1-bit").arg(image.bitsPerComponent);
        if (image.image.isNull())
            label += tr("\nToo large to decode here, or unreadable");
        auto *item = new QListWidgetItem(label, m_images);
        if (!image.image.isNull()) {
            const QPixmap thumb = QPixmap::fromImage(
                image.image.scaled(48, 48, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            item->setIcon(QIcon(thumb));
        }
        item->setToolTip(label);
    }
    m_images->setVisible(!m_pageImages.isEmpty());
    m_imagesSaveAll->setEnabled(
        std::any_of(m_pageImages.cbegin(), m_pageImages.cend(),
                    [](const core::EmbeddedImage &image) { return !image.image.isNull(); }));
    m_imageSave->setEnabled(false);
    m_imagesStatus->setText(m_pageImages.isEmpty()
                                ? tr("No embedded images on page %1.").arg(page + 1)
                                : tr("%n image(s) on page %1.", nullptr, m_pageImages.size())
                                      .arg(page + 1));
}

void PropertiesPanel::savePageImage(bool all)
{
    if (m_pageImages.isEmpty())
        return;
    const int page = m_imagesPage + 1;
    if (!all) {
        const int row = m_images->currentRow();
        if (row < 0 || row >= m_pageImages.size() || m_pageImages.at(row).image.isNull()) {
            m_imagesStatus->setText(tr("Select an image first."));
            return;
        }
        const QString suggested = tr("page-%1-image-%2.png").arg(page).arg(row + 1);
        const QString path = QFileDialog::getSaveFileName(this, tr("Save image"), suggested,
                                                          tr("PNG images (*.png)"));
        if (path.isEmpty())
            return;
        m_imagesStatus->setText(m_pageImages.at(row).image.save(path, "PNG")
                                    ? tr("Saved %1.").arg(QFileInfo(path).fileName())
                                    : tr("Could not write %1.").arg(QFileInfo(path).fileName()));
        return;
    }
    const QString folder = QFileDialog::getExistingDirectory(this, tr("Save all images to"));
    if (folder.isEmpty())
        return;
    int written = 0;
    int skipped = 0;
    for (int index = 0; index < m_pageImages.size(); ++index) {
        const core::EmbeddedImage &image = m_pageImages.at(index);
        if (image.image.isNull()) {
            ++skipped;
            continue;
        }
        QString path = QDir(folder).filePath(
            tr("page-%1-image-%2.png").arg(page).arg(index + 1));
        // Never overwrite quietly: a second export gets its own names.
        int suffix = 2;
        while (QFileInfo::exists(path)) {
            path = QDir(folder).filePath(
                tr("page-%1-image-%2-%3.png").arg(page).arg(index + 1).arg(suffix++));
        }
        if (image.image.save(path, "PNG"))
            ++written;
        else
            ++skipped;
    }
    m_imagesStatus->setText(skipped == 0
                                ? tr("Saved %n image(s).", nullptr, written)
                                : tr("Saved %1 image(s); %2 could not be written.")
                                      .arg(written)
                                      .arg(skipped));
}


void PropertiesPanel::refresh()
{
    const auto document = m_session ? m_session->document() : nullptr;
    if (!document) {
        for (QLabel *field : { m_fileName, m_location, m_fileSize, m_format, m_pageCount, m_saved,
                               m_creator, m_producer, m_created, m_modified, m_encryption,
                               m_pageNumber, m_paper, m_pageMillimetres, m_pagePoints,
                               m_pageRotation, m_viewRotation }) {
            setValue(field, QStringLiteral("—"));
        }
        for (QLabel *permission : { m_permPrint, m_permEdit, m_permCopy, m_permComment, m_permForm,
                                    m_permAssemble }) {
            setPermission(permission, false);
            permission->setText(QStringLiteral("—"));
        }
        for (QLineEdit *editor : { m_title, m_author, m_subject, m_keywords }) {
            editor->clear();
            editor->setEnabled(false);
        }
        for (QLabel *field : { m_statAnnotations, m_statForms, m_statFiles, m_statLayers,
                               m_statImages, m_statFonts, m_statSizes, m_statOutline,
                               m_statJavaScript }) {
            setValue(field, QStringLiteral("—"));
        }
        m_statStatus->clear();
        m_statsDocument = nullptr;
        m_inspect->setEnabled(false);
        m_prefsDocument = nullptr;
        m_xmpDocument = nullptr;
        m_viewerPrefs->setEnabled(false);
        m_xmpState->setText(tr("Open a PDF to see its XMP metadata."));
        m_xmpEdit->setEnabled(false);
        m_xmpRemove->setEnabled(false);
        m_pageImages.clear();
        m_images->clear();
        m_images->setVisible(false);
        m_imagesDocument = nullptr;
        m_imagesPage = -1;
        m_imagesLoad->setEnabled(false);
        m_imageSave->setEnabled(false);
        m_imagesSaveAll->setEnabled(false);
        m_imagesStatus->clear();
        m_selectionEmpty->setVisible(true);
        m_selectionBody->setVisible(false);
        m_shownObject = 0;
        return;
    }

    const core::DocumentInfo &info = document->info();
    const QFileInfo file(document->filePath());
    const bool onDisk = !document->filePath().isEmpty();
    setValue(m_fileName, onDisk ? orDash(file.fileName()) : tr("Untitled"));
    setValue(m_location, onDisk ? orDash(file.absolutePath()) : tr("Not saved yet"));
    m_location->setToolTip(document->filePath());
    setValue(m_fileSize,
             info.fileSize > 0 ? QLocale::system().formattedDataSize(info.fileSize)
                               : QStringLiteral("—"));
    setValue(m_format, orDash(info.format));
    setValue(m_pageCount, QString::number(document->pageCount()));
    setValue(m_saved, m_session->isModified() ? tr("Unsaved changes") : tr("Saved"));
    setValue(m_creator, orDash(info.creator));
    setValue(m_producer, orDash(info.producer));
    setValue(m_created, humanPdfDate(info.creationDate));
    setValue(m_modified, humanPdfDate(info.modificationDate));

    const bool pdf = document->isPdf();
    m_metaEditors->setEnabled(pdf);
    for (QLineEdit *editor : { m_title, m_author, m_subject, m_keywords })
        editor->setEnabled(pdf);
    if (pdf && m_metaStatus->text().startsWith(tr("This format")))
        m_metaStatus->clear();
    setEditor(m_title, info.title);
    setEditor(m_author, info.author);
    setEditor(m_subject, info.subject);
    setEditor(m_keywords, info.keywords);
    if (!pdf)
        m_metaStatus->setText(tr("This format can be read. Description is stored only in a PDF."));

    m_inspect->setEnabled(true);
    if (m_statsDocument != document.get()) {
        // Counts from another document (or before an edit reopened it) would
        // be wrong, so say so instead of showing stale numbers.
        if (m_statsDocument != nullptr)
            m_statStatus->setText(tr("The document changed. Inspect again for fresh counts."));
        m_statsDocument = nullptr;
    }
    m_viewerPrefs->setEnabled(pdf);
    // Populate only for a new document object: refresh also runs on page
    // changes, and must not wipe choices the user has not applied yet. An
    // edit reopens the document, so applying gets fresh values back.
    if (pdf && m_prefsDocument != document.get()) {
        m_prefsDocument = document.get();
        const core::ViewerPreferences preferences = document->viewerPreferences();
        const QSignalBlocker blockMode(m_prefPageMode);
        const QSignalBlocker blockLayout(m_prefPageLayout);
        m_prefPageMode->setCurrentIndex(
            m_prefPageMode->findData(static_cast<int>(preferences.pageMode)));
        m_prefPageLayout->setCurrentIndex(
            m_prefPageLayout->findData(static_cast<int>(preferences.pageLayout)));
        m_prefDocTitle->setChecked(preferences.displayDocTitle);
        m_prefHideToolbar->setChecked(preferences.hideToolbar);
        m_prefHideMenuBar->setChecked(preferences.hideMenuBar);
        m_prefFitWindow->setChecked(preferences.fitWindow);
        m_prefCenterWindow->setChecked(preferences.centerWindow);
    }
    if (m_xmpDocument != document.get()) {
        m_xmpDocument = document.get();
        const QByteArray xmp = pdf ? document->xmpMetadata() : QByteArray();
        m_xmpState->setText(!pdf ? tr("XMP metadata is stored only in a PDF.")
                                 : xmp.isEmpty()
                                     ? tr("This PDF has no XMP metadata packet.")
                                     : tr("This PDF carries an XMP packet (%1).")
                                           .arg(QLocale::system().formattedDataSize(xmp.size())));
        m_xmpRemove->setEnabled(pdf && !xmp.isEmpty());
    }
    m_xmpEdit->setEnabled(pdf);
    m_imagesLoad->setEnabled(true);
    if (m_imagesDocument != document.get()
        || m_imagesPage != m_session->currentPage()) {
        if (!m_pageImages.isEmpty())
            m_imagesStatus->setText(tr("Page changed. Show images again for this page."));
        m_pageImages.clear();
        m_images->clear();
        m_images->setVisible(false);
        m_imageSave->setEnabled(false);
        m_imagesSaveAll->setEnabled(false);
        m_imagesDocument = nullptr;
        m_imagesPage = -1;
    }

    setValue(m_encryption, document->isEncrypted() ? tr("Password protected") : tr("None"));
    const core::DocumentPermissions &allowed = document->permissions();
    setPermission(m_permPrint, allowed.print);
    setPermission(m_permEdit, allowed.modify);
    setPermission(m_permCopy, allowed.copy);
    setPermission(m_permComment, allowed.annotate);
    setPermission(m_permForm, allowed.form);
    setPermission(m_permAssemble, allowed.assemble);

    const int pageIndex = m_session->currentPage();
    const QSizeF size = document->pageSizePoints(pageIndex);
    setValue(m_pageNumber, tr("%1 of %2").arg(pageIndex + 1).arg(document->pageCount()));
    setValue(m_paper, paperName(size));
    setValue(m_pageMillimetres, millimetres(size));
    setValue(m_pagePoints, pointsLabel(size));
    setValue(m_pageRotation, tr("%1°").arg(document->pageRotation(pageIndex)));
    setValue(m_viewRotation, tr("%1°").arg(m_session->rotation()));

    core::Annotation selected;
    bool hasSelection = false;
    if (m_session->selectedAnnotation() != 0) {
        const int selectedPage = m_session->selectedAnnotationPage();
        for (const core::Annotation &annotation : m_session->annotationsOnPage(selectedPage)) {
            if (annotation.objectNumber == m_session->selectedAnnotation()) {
                selected = annotation;
                hasSelection = true;
                break;
            }
        }
    }

    m_shownObject = hasSelection ? selected.objectNumber : 0;
    m_selectionEmpty->setVisible(!hasSelection);
    m_selectionBody->setVisible(hasSelection);
    if (!hasSelection)
        return;

    setValue(m_selType, core::annotations::displayName(selected.type));
    setValue(m_selPage, QString::number(selected.pageIndex + 1));
    setValue(m_selAuthor, orDash(selected.author));
    setValue(m_selModified, selected.modified.isValid()
                                ? QLocale::system().toString(selected.modified, QLocale::ShortFormat)
                                : QStringLiteral("—"));

    QString detail = QStringLiteral("—");
    if (selected.type == core::AnnotationType::Stamp && !selected.iconName.isEmpty())
        detail = selected.iconName;
    else if (selected.type == core::AnnotationType::Line)
        detail = tr("Line");
    setValue(m_selExtra, detail);
    setValue(m_selBorder, tr("%1 pt").arg(selected.borderWidth, 0, 'f', 1));
    {
        // Blocked: refresh reflects the document, it is not a user toggle.
        const QSignalBlocker blockPrint(m_selPrint);
        const QSignalBlocker blockHidden(m_selHidden);
        m_selPrint->setChecked(selected.print);
        m_selHidden->setChecked(selected.hidden);
    }
    m_selPrint->setEnabled(selected.editable);
    m_selHidden->setEnabled(selected.editable);
    if (!m_selX->hasFocus() && !m_selY->hasFocus() && !m_selW->hasFocus() && !m_selH->hasFocus()) {
        const QSignalBlocker blockX(m_selX);
        const QSignalBlocker blockY(m_selY);
        const QSignalBlocker blockW(m_selW);
        const QSignalBlocker blockH(m_selH);
        m_selX->setValue(selected.rect.x());
        m_selY->setValue(selected.rect.y());
        m_selW->setValue(selected.rect.width());
        m_selH->setValue(selected.rect.height());
    }
    const bool boxEditable = selected.editable && selected.type != core::AnnotationType::Ink
        && selected.type != core::AnnotationType::Highlight
        && selected.type != core::AnnotationType::Underline
        && selected.type != core::AnnotationType::StrikeOut
        && selected.type != core::AnnotationType::Squiggly;
    for (QDoubleSpinBox *box : { m_selX, m_selY, m_selW, m_selH })
        box->setEnabled(boxEditable);

    m_selColor->setIcon(colorWell(selected.color));
    m_selColor->setEnabled(selected.editable);
    m_selOpacity->setEnabled(selected.editable);
    m_selContents->setEnabled(selected.editable);
    m_selDelete->setEnabled(selected.editable);
    if (!m_selOpacity->isSliderDown()) {
        const QSignalBlocker blocker(m_selOpacity);
        m_selOpacity->setValue(qRound(selected.opacity * 100.0));
        m_selOpacityValue->setText(tr("%1%").arg(m_selOpacity->value()));
    }
    if (!m_selContents->hasFocus()) {
        const QSignalBlocker blocker(m_selContents);
        if (m_selContents->toPlainText() != selected.contents)
            m_selContents->setPlainText(selected.contents);
    }
    m_selStatus->setText(selected.editable
                             ? QString()
                             : tr("This item can be viewed here, and is edited from its own tool."));
}

} // namespace sweet::ui
