#include "ui/dialogs/JavaScriptDialog.h"

#include "core/pdf/MuContext.h"
#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace sweet::ui {

JavaScriptDialog::JavaScriptDialog(core::DocumentSession *session, QWidget *parent)
    : QDialog(parent)
    , m_session(session)
{
    setWindowTitle(tr("Document JavaScript"));
    setModal(true);
    resize(620, 480);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(14);

    auto *heading = new QLabel(tr("Document JavaScript"), this);
    heading->setFont(themeFont(TextRole::Title));
    layout->addWidget(heading);

    auto *warning = new QLabel(
        tr("Warning: scripts embedded in a PDF can be malicious. SweetPDF does not "
           "run them, but another reader might. Review the code below, and remove "
           "anything you did not expect to find. Removal can be undone."),
        this);
    warning->setObjectName(QStringLiteral("SectionLabel"));
    warning->setWordWrap(true);
    layout->addWidget(warning);

    m_list = new QListWidget(this);
    m_list->setAccessibleName(tr("JavaScript actions"));
    layout->addWidget(m_list, 1);

    m_preview = new QPlainTextEdit(this);
    m_preview->setAccessibleName(tr("Selected script code (read-only)"));
    m_preview->setReadOnly(true);
    m_preview->setPlaceholderText(tr("Select a script to see its code."));
    layout->addWidget(m_preview, 1);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    layout->addWidget(m_status);

    auto *row = new QHBoxLayout;
    m_removeSelected = new QPushButton(tr("Remove Selected"), this);
    m_removeSelected->setAccessibleName(tr("Remove the selected JavaScript action"));
    m_removeAll = new QPushButton(tr("Remove All"), this);
    m_removeAll->setAccessibleName(
        tr("Remove all JavaScript, including open and additional actions"));
    row->addWidget(m_removeSelected);
    row->addWidget(m_removeAll);
    row->addStretch(1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    row->addWidget(buttons);
    layout->addLayout(row);

    connect(m_list, &QListWidget::currentRowChanged, this,
            [this](int) { updatePreview(); });
    connect(m_removeSelected, &QPushButton::clicked, this,
            &JavaScriptDialog::removeSelected);
    connect(m_removeAll, &QPushButton::clicked, this, &JavaScriptDialog::removeAll);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    refresh();
}

void JavaScriptDialog::refresh()
{
    const int previousRow = m_list->currentRow();
    m_list->clear();
    const auto document = m_session ? m_session->document() : nullptr;
    const QList<core::JavaScriptAction> actions =
        document ? document->javaScriptActions() : QList<core::JavaScriptAction>{};
    for (const core::JavaScriptAction &action : actions) {
        auto *item = new QListWidgetItem(action.name, m_list);
        // The code rides along so the preview never has to re-read a document
        // that a removal has just replaced underneath the dialog.
        item->setData(Qt::UserRole, action.code);
    }
    if (m_list->count() > 0)
        m_list->setCurrentRow(qBound(0, previousRow, m_list->count() - 1));
    m_removeSelected->setEnabled(m_list->count() > 0);
    // Remove All stays available with an empty list: an open or additional
    // action can hide a script that the name tree does not list.
    m_removeAll->setEnabled(document && document->isPdf());
    if (m_list->count() == 0) {
        m_status->setText(
            tr("No document JavaScript actions were found. \"Remove All\" also "
               "clears open and additional actions, in case a script hides there."));
    } else {
        m_status->setText(tr("%n JavaScript action(s) found.", nullptr, m_list->count()));
    }
    updatePreview();
}

void JavaScriptDialog::updatePreview()
{
    QListWidgetItem *item = m_list->currentItem();
    m_preview->setPlainText(item ? item->data(Qt::UserRole).toString() : QString());
    m_removeSelected->setEnabled(item != nullptr);
}

void JavaScriptDialog::removeSelected()
{
    QListWidgetItem *item = m_list->currentItem();
    if (!item || !m_session)
        return;
    const QString name = item->text();
    const auto choice = QMessageBox::question(
        this, tr("Remove JavaScript"),
        tr("Remove the script \"%1\"? This can be undone.").arg(name),
        QMessageBox::Cancel | QMessageBox::Yes, QMessageBox::Cancel);
    if (choice != QMessageBox::Yes)
        return;

    QString error;
    const bool removed = m_session->applyStructuralEdit(
        tr("Remove JavaScript"),
        [name](core::PdfDocument &document) {
            if (!document.removeJavaScript(name))
                throw core::MuError(tr("That script could not be removed."));
        },
        &error);
    if (!removed) {
        QMessageBox::warning(this, tr("Could not remove the script"),
                             error.isEmpty() ? tr("Nothing was changed.") : error);
        return;
    }
    m_changed = true;
    refresh();
    m_status->setText(tr("Removed \"%1\". Undo restores it.").arg(name));
}

void JavaScriptDialog::removeAll()
{
    if (!m_session)
        return;
    const auto choice = QMessageBox::question(
        this, tr("Remove all JavaScript"),
        tr("Remove every document script, including open and additional actions? "
           "This can be undone."),
        QMessageBox::Cancel | QMessageBox::Yes, QMessageBox::Cancel);
    if (choice != QMessageBox::Yes)
        return;

    int removed = 0;
    QString error;
    const bool changed = m_session->applyStructuralEdit(
        tr("Remove all JavaScript"),
        [&removed](core::PdfDocument &document) {
            // Zero here can still be a real change: only an open action was
            // present. The snapshot comparison in applyStructuralEdit decides
            // whether anything actually changed, so do not throw on zero.
            removed = document.removeAllJavaScript();
        },
        &error);
    if (!changed) {
        if (!error.isEmpty())
            QMessageBox::warning(this, tr("Could not remove JavaScript"), error);
        else
            m_status->setText(tr("No JavaScript or open actions were found to remove."));
        return;
    }
    m_changed = true;
    refresh();
    m_status->setText(removed > 0
                          ? tr("Removed %n script(s) and any open actions. "
                               "Undo restores them.",
                               nullptr, removed)
                          : tr("Removed the open or additional actions. "
                               "Undo restores them."));
}

} // namespace sweet::ui
