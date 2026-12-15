#include "ui/dialogs/FontsDialog.h"

#include "ui/theme/Theme.h"

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QTableWidget>
#include <QVBoxLayout>

namespace sweet::ui {

FontsDialog::FontsDialog(const QList<core::FontInfo> &fonts, bool isPdf, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Fonts"));
    setModal(true);
    resize(560, 420);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(14);

    auto *heading = new QLabel(tr("Fonts in this document"), this);
    heading->setFont(themeFont(TextRole::Title));
    layout->addWidget(heading);

    int embedded = 0;
    for (const core::FontInfo &font : fonts) {
        if (font.embedded)
            ++embedded;
    }
    auto *summary = new QLabel(this);
    summary->setWordWrap(true);
    if (!isPdf) {
        summary->setText(tr("Font details are only available for PDF documents."));
    } else if (fonts.isEmpty()) {
        summary->setText(tr("No fonts were found in the page or form resources."));
    } else {
        summary->setText(
            tr("%n font(s), %1 embedded. A font that is not embedded is substituted "
               "by the reader, so the document may look different elsewhere. A subset "
               "carries only the glyphs the document uses.",
               nullptr, int(fonts.size()))
                .arg(embedded));
    }
    layout->addWidget(summary);

    auto *table = new QTableWidget(int(fonts.size()), 4, this);
    table->setAccessibleName(tr("Fonts used by this document"));
    table->setHorizontalHeaderLabels(
        { tr("Name"), tr("Type"), tr("Embedded"), tr("Subset") });
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(false);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int row = 0; row < fonts.size(); ++row) {
        const core::FontInfo &font = fonts.at(row);
        const QStringList cells = { font.name,
                                    font.type.isEmpty() ? tr("Unknown") : font.type,
                                    font.embedded ? tr("Yes") : tr("No"),
                                    font.subset ? tr("Yes") : tr("No") };
        for (int column = 0; column < cells.size(); ++column)
            table->setItem(row, column, new QTableWidgetItem(cells.at(column)));
    }
    table->resizeColumnsToContents();
    table->setSortingEnabled(true);
    layout->addWidget(table, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

} // namespace sweet::ui
