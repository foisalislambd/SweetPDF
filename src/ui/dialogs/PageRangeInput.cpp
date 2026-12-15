#include "ui/dialogs/PageRangeInput.h"

#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

namespace sweet::ui {

QList<int> parsePageRange(const QString &text, int pageCount)
{
    QList<int> pages;
    if (pageCount <= 0)
        return pages;

    QString trimmed = text.trimmed();
    // People paste ranges with typographic dashes; treat them as hyphens.
    trimmed.replace(QChar(0x2013), QLatin1Char('-')).replace(QChar(0x2014), QLatin1Char('-'));
    const QString lowered = trimmed.toLower();
    if (trimmed.isEmpty() || lowered == QLatin1String("all") || lowered == QLatin1String("odd")
        || lowered == QLatin1String("even")) {
        pages.reserve(pageCount);
        for (int index = 0; index < pageCount; ++index) {
            if (lowered == QLatin1String("odd") && index % 2 != 0)
                continue;
            if (lowered == QLatin1String("even") && index % 2 == 0)
                continue;
            pages.append(index);
        }
        return pages;
    }

    const QStringList parts =
        trimmed.split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        const QString piece = part.trimmed();
        if (piece.isEmpty())
            continue;

        const QString word = piece.toLower();
        if (word == QLatin1String("odd") || word == QLatin1String("even")) {
            for (int index = 0; index < pageCount; ++index) {
                if ((word == QLatin1String("odd")) == (index % 2 == 0))
                    pages.append(index);
            }
            continue;
        }

        const int dash = piece.indexOf(QLatin1Char('-'), 1);
        if (dash < 0) {
            bool ok = false;
            const int page = piece.toInt(&ok);
            if (ok && page >= 1 && page <= pageCount)
                pages.append(page - 1);
            continue;
        }

        bool fromOk = false;
        bool toOk = false;
        const int from = piece.left(dash).trimmed().toInt(&fromOk);
        const QString tail = piece.mid(dash + 1).trimmed();
        // "5-" means "from five to the end", which is how print dialogs behave.
        const int to = tail.isEmpty() ? pageCount : tail.toInt(&toOk);
        if (!fromOk || (!toOk && !tail.isEmpty()))
            continue;

        for (int page = qMax(1, from); page <= qMin(pageCount, to); ++page)
            pages.append(page - 1);
    }

    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    return pages;
}

QString formatPageRange(const QList<int> &pages)
{
    if (pages.isEmpty())
        return {};

    QList<int> sorted = pages;
    std::sort(sorted.begin(), sorted.end());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());

    QStringList parts;
    int runStart = sorted.first();
    int previous = runStart;

    const auto flush = [&parts](int start, int end) {
        parts.append(start == end ? QString::number(start + 1)
                                  : QStringLiteral("%1-%2").arg(start + 1).arg(end + 1));
    };

    for (int index = 1; index < sorted.size(); ++index) {
        const int page = sorted.at(index);
        if (page == previous + 1) {
            previous = page;
            continue;
        }
        flush(runStart, previous);
        runStart = page;
        previous = page;
    }
    flush(runStart, previous);

    return parts.join(QStringLiteral(", "));
}

} // namespace sweet::ui
