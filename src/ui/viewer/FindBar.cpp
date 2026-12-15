#include "ui/viewer/FindBar.h"

#include "core/pdf/PdfDocument.h"
#include "core/session/DocumentSession.h"
#include "ui/theme/Theme.h"

#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QTimer>
#include <QToolButton>

#include <QElapsedTimer>

namespace sweet::ui {
namespace {

/// Time budget per scan tick. A fixed page count janks on dense pages and
/// crawls on light ones; a budget keeps typing smooth either way.
constexpr int scanBudgetMs = 8;

QToolButton *makeToggle(const QString &tooltip)
{
    auto *button = new QToolButton;
    button->setCheckable(true);
    button->setToolTip(tooltip);
    button->setAutoRaise(true);
    button->setIconSize(QSize(16, 16));
    return button;
}

} // namespace

FindBar::FindBar(core::DocumentSession *session, QWidget *parent)
    : QFrame(parent)
    , m_session(session)
{
    setObjectName(QStringLiteral("FloatingBar"));
    setAttribute(Qt::WA_StyledBackground, true);
    Theme::setElevation(this, Elevation::High);
    hide();

    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(10, 7, 8, 7);
    row->setSpacing(4);

    m_field = new QLineEdit(this);
    m_field->setPlaceholderText(tr("Find in document"));
    m_field->setAccessibleName(tr("Find in document"));
    m_field->installEventFilter(this);
    m_field->setClearButtonEnabled(true);
    m_field->setMinimumWidth(140);
    row->addWidget(m_field);

    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("Caption"));
    m_status->setMinimumWidth(74);
    m_status->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_status->setAccessibleName(tr("Search results"));
    m_status->setFont(themeFont(TextRole::Small));
    row->addWidget(m_status);

    m_caseButton = makeToggle(tr("Match case"));
    m_wordsButton = makeToggle(tr("Whole words only"));
    m_regexButton = makeToggle(tr("Regular expression"));
    m_regexButton->setText(QStringLiteral(".*"));
    m_regexButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_redactButton = makeToggle(tr("Mark every match for redaction"));
    m_redactButton->setCheckable(false);
    m_previousButton = makeToggle(tr("Previous match (Shift+F3)"));
    m_previousButton->setCheckable(false);
    m_nextButton = makeToggle(tr("Next match (F3)"));
    m_nextButton->setCheckable(false);
    m_closeButton = makeToggle(tr("Close (Esc)"));
    m_closeButton->setCheckable(false);

    for (QToolButton *button : { m_caseButton, m_wordsButton, m_regexButton, m_redactButton,
                                 m_previousButton, m_nextButton, m_closeButton }) {
        button->setParent(this);
        row->addWidget(button);
    }

    m_caseButton->setAccessibleName(tr("Match case"));
    m_wordsButton->setAccessibleName(tr("Whole words only"));
    m_regexButton->setAccessibleName(tr("Regular expression"));
    m_redactButton->setAccessibleName(tr("Mark every match for redaction"));
    m_previousButton->setAccessibleName(tr("Previous match"));
    m_nextButton->setAccessibleName(tr("Next match"));
    m_closeButton->setAccessibleName(tr("Close find bar"));

    applyThemeIcons();
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        applyThemeIcons();
        Theme::setElevation(this, Elevation::High);
    });

    m_scanner = new QTimer(this);
    m_scanner->setInterval(0);
    connect(m_scanner, &QTimer::timeout, this, &FindBar::scanNextChunk);

    connect(m_field, &QLineEdit::textChanged, this, &FindBar::restartSearch);
    connect(m_field, &QLineEdit::returnPressed, this, &FindBar::findNext);
    connect(m_caseButton, &QToolButton::toggled, this, &FindBar::restartSearch);
    connect(m_wordsButton, &QToolButton::toggled, this, &FindBar::restartSearch);
    connect(m_regexButton, &QToolButton::toggled, this, [this](bool on) {
        m_wordsButton->setEnabled(!on);
        restartSearch();
    });
    connect(m_nextButton, &QToolButton::clicked, this, &FindBar::findNext);
    connect(m_previousButton, &QToolButton::clicked, this, &FindBar::findPrevious);
    connect(m_redactButton, &QToolButton::clicked, this, &FindBar::redactRequested);
    connect(m_closeButton, &QToolButton::clicked, this, &FindBar::dismiss);

    // A new document invalidates every hit. While the bar is hidden there is
    // nothing to search for: scanning anyway would highlight matches and jump
    // the view on open, for a query the reader dismissed earlier.
    connect(m_session, &core::DocumentSession::documentChanged, this, [this] {
        if (isVisible())
            restartSearch();
        else {
            m_scanner->stop();
            m_hits.clear();
            m_byPage.clear();
            m_current = -1;
            m_needle.clear();
            updateStatus();
        }
    });

    updateStatus();
}

void FindBar::applyThemeIcons()
{
    m_caseButton->setIcon(icon(QStringLiteral("case-sensitive")));
    m_wordsButton->setIcon(icon(QStringLiteral("whole-word")));
    m_redactButton->setIcon(icon(QStringLiteral("redact")));
    m_previousButton->setIcon(icon(QStringLiteral("chevron-up")));
    m_nextButton->setIcon(icon(QStringLiteral("chevron-down")));
    m_closeButton->setIcon(icon(QStringLiteral("close")));
}

void FindBar::activate(const QString &initialText)
{
    const bool seeded = !initialText.isEmpty() && initialText != m_field->text();
    if (seeded) {
        // setText fires textChanged, which already restarts the search.
        const QSignalBlocker blocker(m_field);
        m_field->setText(initialText);
    }
    show();
    raise();
    m_field->setFocus();
    m_field->selectAll();
    if (!m_field->text().isEmpty())
        restartSearch();
}

void FindBar::dismiss()
{
    m_scanner->stop();
    hide();
    m_hits.clear();
    m_byPage.clear();
    m_current = -1;
    m_needle.clear();
    m_searchError.clear();
    updateStatus();
    Q_EMIT matchesChanged(m_byPage);
    Q_EMIT dismissed();
}

int FindBar::matchCount() const
{
    return int(m_hits.size());
}

QString FindBar::query() const
{
    return m_field->text();
}

bool FindBar::matchCase() const
{
    return m_caseButton->isChecked();
}

bool FindBar::wholeWords() const
{
    return m_wordsButton->isChecked() && !m_regexButton->isChecked();
}

bool FindBar::regularExpression() const
{
    return m_regexButton->isChecked();
}

void FindBar::restartSearch()
{
    m_scanner->stop();
    m_hits.clear();
    m_byPage.clear();
    m_current = -1;
    m_needle = m_field->text();
    m_nextPageToScan = 0;
    m_pendingJumpToFirst = true;
    m_searchError.clear();

    Q_EMIT matchesChanged(m_byPage);

    if (m_needle.isEmpty() || !m_session->isLoaded()) {
        updateStatus();
        return;
    }

    // Start from the page being read, wrapping at the end, so the first hit found
    // is the one nearest to where the reader is.
    m_scanStartPage = qBound(0, m_session->currentPage(), m_session->pageCount() - 1);
    m_scanner->start();
    updateStatus();
}

void FindBar::scanNextChunk()
{
    const auto &document = m_session->document();
    if (!document || m_needle.isEmpty()) {
        m_scanner->stop();
        return;
    }

    const int pages = document->pageCount();
    const int startPage = m_scanStartPage;
    const auto sensitivity = m_caseButton->isChecked() ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const bool wholeWords = m_wordsButton->isChecked();

    QElapsedTimer budget;
    budget.start();
    // At least one page per tick, then as many as fit in the budget.
    for (int step = 0; m_nextPageToScan < pages
         && (step == 0 || budget.elapsed() < scanBudgetMs);
         ++step) {
        // Scanned in reading order starting at the current page, so results come
        // back in the order the reader will meet them.
        const int pageIndex = (startPage + m_nextPageToScan) % pages;
        ++m_nextPageToScan;

        auto page = document->page(pageIndex);
        if (!page)
            continue;

        core::PdfPage::FindOptions options;
        options.matchCase = sensitivity == Qt::CaseSensitive;
        options.wholeWords = wholeWords && !m_regexButton->isChecked();
        options.regularExpression = m_regexButton->isChecked();
        const core::PdfPage::FindResult found = page->findText(m_needle, options);
        if (!found.error.isEmpty()) {
            m_searchError = found.error;
            m_scanner->stop();
            break;
        }
        if (found.ranges.isEmpty())
            continue;

        m_byPage.insert(pageIndex, found.ranges);
        for (const core::TextRange &range : found.ranges)
            m_hits.append({ pageIndex, range });
    }

    if (!m_hits.isEmpty()) {
        Q_EMIT matchesChanged(m_byPage);
        if (m_pendingJumpToFirst) {
            m_pendingJumpToFirst = false;
            stepTo(0);
        }
    }

    if (m_nextPageToScan >= pages)
        m_scanner->stop();

    updateStatus();
}

void FindBar::stepTo(int flatIndex)
{
    if (m_hits.isEmpty())
        return;

    const int count = int(m_hits.size());
    m_current = ((flatIndex % count) + count) % count;
    const Hit &hit = m_hits.at(m_current);
    Q_EMIT currentMatchChanged(hit.pageIndex, hit.range);
    updateStatus();
}

void FindBar::findNext()
{
    if (m_hits.isEmpty()) {
        if (!m_needle.isEmpty() && !m_scanner->isActive())
            restartSearch();
        return;
    }
    stepTo(m_current + 1);
}

void FindBar::findPrevious()
{
    if (m_hits.isEmpty())
        return;
    stepTo(m_current - 1);
}

void FindBar::updateStatus()
{
    const bool enabled = !m_hits.isEmpty();
    m_nextButton->setEnabled(enabled);
    m_previousButton->setEnabled(enabled);
    m_redactButton->setEnabled(enabled);

    if (m_needle.isEmpty()) {
        m_status->clear();
        return;
    }
    if (m_hits.isEmpty()) {
        if (!m_searchError.isEmpty() && !m_scanner->isActive()) {
            m_status->setText(tr("Invalid pattern"));
            m_status->setToolTip(m_searchError);
        } else {
            m_status->setToolTip(QString());
            m_status->setText(m_scanner->isActive() ? tr("Searching…") : tr("No results"));
        }
        return;
    }

    const QString position = m_current >= 0 ? QString::number(m_current + 1) : QStringLiteral("–");
    m_status->setText(m_scanner->isActive()
                          ? tr("%1 of %2+").arg(position).arg(m_hits.size())
                          : tr("%1 of %2").arg(position).arg(m_hits.size()));
}

bool FindBar::eventFilter(QObject *watched, QEvent *event)
{
    // Shift+Enter walks backwards, as in browsers; returnPressed alone cannot
    // tell the two apart.
    if (watched == m_field && event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
            && key->modifiers().testFlag(Qt::ShiftModifier)) {
            findPrevious();
            return true;
        }
    }
    return QFrame::eventFilter(watched, event);
}

void FindBar::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Escape) {
        dismiss();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_F3) {
        if (event->modifiers().testFlag(Qt::ShiftModifier))
            findPrevious();
        else
            findNext();
        event->accept();
        return;
    }
    QFrame::keyPressEvent(event);
}

} // namespace sweet::ui
