#include "core/render/PageCache.h"

#include <QMutexLocker>

#include <climits>

namespace sweet::core {
namespace {

int costKilobytes(const QImage &image)
{
    return int(qBound<qsizetype>(qsizetype(1), image.sizeInBytes() / 1024,
                                 qsizetype(INT_MAX)));
}

int budgetKilobytes(int megabytes)
{
    return qBound(16, megabytes, 4096) * 1024;
}

} // namespace

PageCache::PageCache(int budgetMegabytes)
    : m_cache(budgetKilobytes(budgetMegabytes))
{
}

QImage PageCache::image(const RenderKey &key) const
{
    const QMutexLocker locker(&m_mutex);
    if (const QImage *cached = m_cache.object(key))
        return *cached;
    return {};
}

bool PageCache::contains(const RenderKey &key) const
{
    const QMutexLocker locker(&m_mutex);
    return m_cache.contains(key);
}

void PageCache::insert(const RenderKey &key, const QImage &image)
{
    if (image.isNull())
        return;

    const QMutexLocker locker(&m_mutex);
    const int cost = costKilobytes(image);
    // A bitmap larger than the whole budget would evict everything else and
    // then itself; serve it to the caller but do not cache it.
    if (cost > m_cache.maxCost())
        return;
    m_cache.insert(key, new QImage(image), cost);
}

void PageCache::invalidatePage(int pageIndex)
{
    const QMutexLocker locker(&m_mutex);
    const QList<RenderKey> keys = m_cache.keys();
    for (const RenderKey &key : keys) {
        if (key.pageIndex == pageIndex)
            m_cache.remove(key);
    }
}

void PageCache::clear()
{
    const QMutexLocker locker(&m_mutex);
    m_cache.clear();
}

void PageCache::setBudgetMegabytes(int megabytes)
{
    const QMutexLocker locker(&m_mutex);
    m_cache.setMaxCost(budgetKilobytes(megabytes));
}

int PageCache::budgetMegabytes() const
{
    const QMutexLocker locker(&m_mutex);
    return m_cache.maxCost() / 1024;
}

} // namespace sweet::core
