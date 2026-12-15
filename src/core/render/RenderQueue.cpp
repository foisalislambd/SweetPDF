#include "core/render/RenderQueue.h"

#include "core/pdf/MuContext.h"
#include "core/util/Logging.h"

#include <QCoreApplication>
#include <QMutexLocker>
#include <QPointer>
#include <QThread>
#include <QThreadPool>

#include <cmath>
#include <memory>

namespace sweet::core {
namespace {

int workerCount()
{
    const int cores = QThread::idealThreadCount();
    return qBound(2, cores - 1, 8);
}

/// The pool every queue shares. Deliberately not a plain static object: a
/// QThreadPool must not outlive QCoreApplication, because its workers touch
/// per-application state as they wind down, and a static would be destroyed
/// after the application is gone.
QThreadPool *&poolSlot()
{
    static QThreadPool *pool = nullptr;
    return pool;
}

QThreadPool *renderPool()
{
    QThreadPool *&pool = poolSlot();
    if (!pool) {
        pool = new QThreadPool;
        pool->setMaxThreadCount(workerCount());
        pool->setObjectName(QStringLiteral("sweetpdf-render"));

        // Post routines run at the start of ~QCoreApplication, which is early
        // enough to stop the workers cleanly. Their thread-local MuPDF contexts
        // are then dropped while the base context is still alive too.
        qAddPostRoutine([] {
            QThreadPool *&owned = poolSlot();
            if (!owned)
                return;
            owned->waitForDone();
            delete owned;
            owned = nullptr;
        });
    }
    return pool;
}

} // namespace

RenderQueue::RenderQueue(QObject *parent)
    : QObject(parent)
    , m_alive(std::make_shared<std::atomic_bool>(true))
{
    qRegisterMetaType<sweet::core::RenderKey>("sweet::core::RenderKey");
}

RenderQueue::~RenderQueue()
{
    // Clearing this first means a job finishing on a worker thread right now
    // returns without touching a queue that is already unwinding. Jobs hold
    // the document and the alive flag by shared_ptr, so they can finish (or
    // bail) safely without this queue. Waiting on the shared pool here used
    // to block closing a tab until every other tab's renders finished too;
    // the pool's post-routine still waits at application shutdown.
    m_alive->store(false);
    discardQueued();
}

void RenderQueue::setDocument(std::shared_ptr<PdfDocument> document)
{
    invalidateContent();
    m_cache.clear();
    m_document = std::move(document);
}

void RenderQueue::invalidateContent()
{
    m_epoch->fetch_add(1, std::memory_order_relaxed);
    {
        const QMutexLocker locker(&m_pendingMutex);
        m_pageEpochs.clear();
    }
    discardQueued();
}

void RenderQueue::invalidatePage(int pageIndex)
{
    const QMutexLocker locker(&m_pendingMutex);
    m_pageEpochs[pageIndex] = m_pageEpochs.value(pageIndex, 0) + 1;
}

QImage RenderQueue::cached(const RenderKey &key) const
{
    return m_cache.image(key);
}

QImage RenderQueue::request(int pageIndex, qreal scale, int rotation, RenderPriority priority)
{
    if (!m_document || pageIndex < 0 || pageIndex >= m_document->pageCount()
        || !std::isfinite(scale) || scale <= 0.0)
        return {};
    scale = qBound(0.01, scale, 32.0);

    const RenderKey key = RenderKey::make(pageIndex, scale, rotation);
    if (QImage hit = m_cache.image(key); !hit.isNull())
        return hit;

    quint64 token = 0;
    {
        const QMutexLocker locker(&m_pendingMutex);
        if (m_pending.contains(key))
            return {};
        token = m_nextToken.fetch_add(1, std::memory_order_relaxed) + 1;
        m_pending.insert(key, token);
    }

    submit(key, priority, token);
    return {};
}

void RenderQueue::submit(const RenderKey &key, RenderPriority priority, quint64 token)
{
    const quint64 generation = m_generation->load(std::memory_order_relaxed);
    const quint64 epoch = m_epoch->load(std::memory_order_relaxed);
    quint64 pageEpoch = 0;
    {
        const QMutexLocker locker(&m_pendingMutex);
        pageEpoch = m_pageEpochs.value(key.pageIndex, 0);
    }
    auto document = m_document;
    auto alive = m_alive;
    QPointer<RenderQueue> self(this);
    // Captured by value so a queued job can tell it is obsolete before it
    // spends a full render on a view nobody is looking at any more.
    auto generationCounter = m_generation;
    auto epochCounter = m_epoch;

    renderPool()->start(
        [self, alive, document, key, generation, epoch, pageEpoch, token, generationCounter,
         epochCounter]() {
            QImage image;
            QString error;
            const bool obsolete = generationCounter->load(std::memory_order_relaxed) != generation
                || epochCounter->load(std::memory_order_relaxed) != epoch;
            if (!obsolete) {
                try {
                    if (auto page = document->page(key.pageIndex))
                        image = page->render(key.scale(), key.rotation);
                } catch (const MuError &failure) {
                    error = failure.details();
                } catch (const std::exception &failure) {
                    error = QString::fromUtf8(failure.what());
                }
            }

            if (!alive->load() || !self)
                return;

            QMetaObject::invokeMethod(
                self, [self, alive, key, image, generation, epoch, pageEpoch, token, error]() {
                    if (alive->load() && self)
                        self->finish(key, image, generation, epoch, pageEpoch, token, error);
                },
                Qt::QueuedConnection);
        },
        static_cast<int>(priority));
}

void RenderQueue::finish(const RenderKey &key, const QImage &image, quint64 generation,
                         quint64 epoch, quint64 pageEpoch, quint64 token, const QString &error)
{
    bool currentPageEpoch = false;
    {
        const QMutexLocker locker(&m_pendingMutex);
        currentPageEpoch = m_pageEpochs.value(key.pageIndex, 0) == pageEpoch;
        // Only the job that owns the pending entry may clear it; a stale
        // finisher must not unblock a duplicate of the current job.
        if (m_pending.value(key, 0) == token)
            m_pending.remove(key);
    }

    const bool currentEpoch = epoch == m_epoch->load(std::memory_order_relaxed);
    const bool currentGeneration = generation == m_generation->load(std::memory_order_relaxed);
    if (!currentEpoch || !currentGeneration || !currentPageEpoch)
        return; // Obsolete: never cache, never signal.

    if (image.isNull()) {
        const QString message =
            error.isEmpty() ? QStringLiteral("The page could not be rendered") : error;
        qCWarning(lcRender) << "Render failed for page" << key.pageIndex + 1 << ":" << message;
        Q_EMIT renderFailed(key.pageIndex, message);
        return;
    }

    m_cache.insert(key, image);
    Q_EMIT rendered(key, image);
}

void RenderQueue::discardQueued()
{
    m_generation->fetch_add(1, std::memory_order_relaxed);
    const QMutexLocker locker(&m_pendingMutex);
    m_pending.clear();
}

} // namespace sweet::core
