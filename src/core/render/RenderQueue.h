#pragma once

#include "core/pdf/PdfDocument.h"
#include "core/render/PageCache.h"
#include "core/render/RenderKey.h"

#include <QImage>
#include <QMutex>
#include <QObject>
#include <QHash>

#include <atomic>
#include <memory>

namespace sweet::core {

/// Rasterises pages on a worker pool and caches the results.
///
/// Views ask for a bitmap and either get it straight from the cache or receive
/// it later through rendered(). Requests carry a generation counter, so a burst
/// of zoom or scroll events can discard everything queued for the old view
/// without waiting for those jobs to finish.
class RenderQueue : public QObject
{
    Q_OBJECT

public:
    explicit RenderQueue(QObject *parent = nullptr);
    ~RenderQueue() override;

    void setDocument(std::shared_ptr<PdfDocument> document);

    /// Bitmap already in the cache, or a null image.
    QImage cached(const RenderKey &key) const;

    /// Queues a render unless the bitmap is cached or the job is already
    /// running. Returns the cached bitmap when there is one.
    QImage request(int pageIndex, qreal scale, int rotation,
                   RenderPriority priority = RenderPriority::Visible);

    /// Makes every queued job obsolete. Jobs already running still finish, but
    /// their results are dropped.
    void discardQueued();

    /// Content changed (edit, new document): queued jobs are obsolete and
    /// in-flight results must not be cached under the new content.
    void invalidateContent();

    /// One page's content changed: in-flight renders of it must not be cached.
    void invalidatePage(int pageIndex);

    PageCache &cache() { return m_cache; }

Q_SIGNALS:
    void rendered(const sweet::core::RenderKey &key, const QImage &image);
    void renderFailed(int pageIndex, const QString &message);

private:
    void submit(const RenderKey &key, RenderPriority priority, quint64 token);
    void finish(const RenderKey &key, const QImage &image, quint64 generation, quint64 epoch,
                quint64 pageEpoch, quint64 token, const QString &error);

    std::shared_ptr<PdfDocument> m_document;
    PageCache m_cache;
    std::shared_ptr<std::atomic<quint64>> m_generation =
        std::make_shared<std::atomic<quint64>>(0);
    /// Bumped whenever the document or its content changes. A render from an
    /// older epoch must never enter the cache: the same key would then serve
    /// the previous document's (or pre-edit) bitmap indefinitely.
    std::shared_ptr<std::atomic<quint64>> m_epoch = std::make_shared<std::atomic<quint64>>(0);
    std::atomic<quint64> m_nextToken{ 0 };

    /// Cleared when this queue starts being destroyed. Jobs already on a worker
    /// thread check it before reaching back into the queue, so closing a document
    /// mid-render cannot touch a half-destroyed object.
    std::shared_ptr<std::atomic_bool> m_alive;

    mutable QMutex m_pendingMutex;
    QHash<RenderKey, quint64> m_pending; ///< Key -> job token that owns it.
    QHash<int, quint64> m_pageEpochs;    ///< Page -> content epoch, under m_pendingMutex.
};

} // namespace sweet::core
