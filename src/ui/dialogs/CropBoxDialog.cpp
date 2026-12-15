#include "ui/dialogs/CropBoxDialog.h"

#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include <cmath>

namespace sweet::ui {
namespace {

// Half an inch: the smallest side the core accepts for a crop box.
constexpr qreal minimumSidePoints = 36.0;

bool sameBox(const QRectF &a, const QRectF &b)
{
    return std::abs(a.left() - b.left()) < 0.01 && std::abs(a.top() - b.top()) < 0.01
        && std::abs(a.width() - b.width()) < 0.01
        && std::abs(a.height() - b.height()) < 0.01;
}

} // namespace

CropBoxDialog::CropBoxDialog(core::DocumentSession *session, int pageIndex, QWidget *parent)
    : QDialog(parent)
    , m_session(session)
    , m_pageIndex(pageIndex)
{
    setWindowTitle(tr("Crop box"));
    setModal(true);

    const auto document = m_session ? m_session->document() : nullptr;
    m_initialBox = document ? document->pageCropBox(m_pageIndex) : QRectF();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(14);

    auto *heading = new QLabel(tr("Crop box for page %1").arg(m_pageIndex + 1), this);
    heading->setFont(themeFont(TextRole::Title));
    layout->addWidget(heading);

    auto *explain = new QLabel(
        tr("PDF coordinates in points (72 pt = 1 inch), measured from the "
           "bottom-left of the page. The box must stay inside the page's media "
           "box and leave at least half an inch on each side. Applying the "
           "same box to every page fails, and changes nothing, if it does not "
           "fit one of them."),
        this);
    explain->setWordWrap(true);
    layout->addWidget(explain);

    auto *form = new QFormLayout;
    form->setSpacing(8);
    const auto field = [this, form](const QString &label, const QString &accessibleName,
                                    qreal value, qreal minimum, qreal maximum) {
        auto *box = new QDoubleSpinBox(this);
        box->setRange(minimum, maximum);
        box->setDecimals(2);
        box->setSuffix(tr(" pt"));
        box->setValue(value);
        box->setAccessibleName(accessibleName);
        form->addRow(label, box);
        return box;
    };
    // pageCropBox() returns raw PDF coordinates, so the rect's top() is the
    // bottom edge on the page; name the fields for the page, not the rect.
    m_left = field(tr("Left edge (x):"), tr("Crop box left edge in points"),
                   m_initialBox.left(), -14400.0, 14400.0);
    m_bottom = field(tr("Bottom edge (y):"), tr("Crop box bottom edge in points"),
                     m_initialBox.top(), -14400.0, 14400.0);
    m_width = field(tr("Width:"), tr("Crop box width in points"), m_initialBox.width(),
                    0.0, 28800.0);
    m_height = field(tr("Height:"), tr("Crop box height in points"),
                     m_initialBox.height(), 0.0, 28800.0);

    m_derived = new QLabel(this);
    m_derived->setAccessibleName(tr("Crop box right and top edges"));
    form->addRow(tr("Right / top edge:"), m_derived);

    m_scope = new QComboBox(this);
    m_scope->setAccessibleName(tr("Pages to apply the crop box to"));
    m_scope->addItem(tr("Current page"), false);
    m_scope->addItem(tr("Every page"), true);
    form->addRow(tr("Apply to:"), m_scope);
    layout->addLayout(form);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Ok, this);
    m_buttons->button(QDialogButtonBox::Ok)->setText(tr("Apply Crop Box"));
    layout->addWidget(m_buttons);

    for (QDoubleSpinBox *box : { m_left, m_bottom, m_width, m_height }) {
        connect(box, &QDoubleSpinBox::valueChanged, this,
                [this](double) { updateDerived(); });
    }
    connect(m_buttons, &QDialogButtonBox::accepted, this, &CropBoxDialog::tryApply);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    if (m_initialBox.isEmpty()) {
        m_status->setText(tr("This page has no readable crop or media box."));
        m_buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
    }
    updateDerived();
}

bool CropBoxDialog::allPages() const
{
    return m_scope && m_scope->currentData().toBool();
}

void CropBoxDialog::updateDerived()
{
    m_derived->setText(tr("%1 pt / %2 pt")
                           .arg(m_left->value() + m_width->value(), 0, 'f', 2)
                           .arg(m_bottom->value() + m_height->value(), 0, 'f', 2));
    if (m_initialBox.isEmpty())
        return;
    const bool tooSmall = m_width->value() < minimumSidePoints
        || m_height->value() < minimumSidePoints;
    m_status->setText(tooSmall ? tr("The crop box must leave at least half an inch "
                                    "(36 pt) on each side.")
                               : QString());
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(!tooSmall);
}

void CropBoxDialog::tryApply()
{
    if (!m_session)
        return;
    const QRectF box(m_left->value(), m_bottom->value(), m_width->value(),
                     m_height->value());
    if (box.width() < minimumSidePoints || box.height() < minimumSidePoints) {
        m_status->setText(tr("The crop box must leave at least half an inch "
                             "(36 pt) on each side."));
        return;
    }
    if (!allPages() && sameBox(box, m_initialBox)) {
        // Nothing to do, and no phantom undo step for an unchanged box.
        accept();
        return;
    }

    const bool everyPage = allPages();
    const int pageIndex = m_pageIndex;
    QString error;
    const bool applied = m_session->applyStructuralEdit(
        everyPage ? tr("Crop box (all pages)") : tr("Crop box"),
        [box, everyPage, pageIndex](core::PdfDocument &document) {
            if (everyPage) {
                for (int index = 0; index < document.pageCount(); ++index)
                    document.setPageCropBox(index, box);
            } else {
                document.setPageCropBox(pageIndex, box);
            }
        },
        &error);
    if (!applied) {
        // Stay open with the typed values intact: the usual cause is a box
        // outside the media box, which is a one-field fix.
        m_status->setText(error.isEmpty()
                              ? tr("The crop box was unchanged, so nothing was applied.")
                              : error);
        return;
    }
    m_changed = true;
    accept();
}

} // namespace sweet::ui
