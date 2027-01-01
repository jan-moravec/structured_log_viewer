#include "models/qt_streaming_log_sink.hpp"

#include "models/row_batch_receiver.hpp"

#include <algorithm>

#include <QMetaObject>
#include <QThread>

#include <cstdint>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace logapp
{

QtStreamingLogSink::QtStreamingLogSink(RowBatchReceiver &receiver, QObject *parent, std::size_t pendingCapacity)
    : QObject(parent), mReceiver(receiver), mPending(pendingCapacity)
{
}

loglib::StopToken QtStreamingLogSink::Arm()
{
    // Bump drops any still-queued OnBatch from a prior parse.
    mGeneration.fetch_add(1, std::memory_order_acq_rel);
    mStopSource.emplace();
    {
        const std::scoped_lock lock(mPausedMutex);
        mPausedBatches.clear();
    }
    // The previous worker has ended by now, because LogModel starts a parse only after the one before has finished or
    // was stopped. Nothing else uses the queue.
    mPending.Reset();
    mDrainScheduled.store(false, std::memory_order_release);
    mOnFinishedCalled.store(false, std::memory_order_release);
    ForgetPause();
    mPausedDropCount.store(0, std::memory_order_release);
    mActive = true;
    return mStopSource->GetToken();
}

void QtStreamingLogSink::RequestStop()
{
    // Only ask the parser to stop. The worker may still deliver its last batches, and they count only while the
    // generation stays the same. DropPendingBatches changes it.
    if (mStopSource.has_value())
    {
        mStopSource->RequestStop();
    }
    // Wake a worker that waits for room in the queue. The caller is about to wait for the worker on the thread that
    // would make room, so both would wait forever.
    mPending.NotifyStop();
}

void QtStreamingLogSink::DropPendingBatches()
{
    // Caller must have joined the worker first so no further callbacks
    // can capture the new generation.
    mGeneration.fetch_add(1, std::memory_order_acq_rel);
    {
        const std::scoped_lock lock(mPausedMutex);
        mPausedBatches.clear();
    }
    // Throw away what the worker left. The new generation above makes a queued drain do nothing.
    (void)mPending.DrainAll();
    mPending.Reset();
    mDrainScheduled.store(false, std::memory_order_release);
    ForgetPause();
    mActive = false;
}

void QtStreamingLogSink::ForgetPause() noexcept
{
    mPaused.store(false, std::memory_order_release);
    mPausedByUser = false;
    mHolds = 0;
    mFinishAfterHold.reset();
}

bool QtStreamingLogSink::IsActive() const noexcept
{
    return mActive;
}

void QtStreamingLogSink::Pause() noexcept
{
    mPausedByUser = true;
    mPaused.store(true, std::memory_order_release);
}

void QtStreamingLogSink::Resume()
{
    Q_ASSERT(QThread::currentThread() == thread());
    mPausedByUser = false;
    if (mHolds == 0)
    {
        HandOverPausedRows();
    }
}

std::uint64_t QtStreamingLogSink::Hold()
{
    Q_ASSERT(QThread::currentThread() == thread());
    mPaused.store(true, std::memory_order_release);
    if (mHolds == 0)
    {
        // Batches from before the pause still wait in the queue. Take them now, so that they do not come later.
        DrainNow();
        mDropCountAtHold = PausedDropCount();
    }
    ++mHolds;
    return mGeneration.load(std::memory_order_acquire);
}

void QtStreamingLogSink::Release(std::uint64_t hold)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!IsHeldBy(hold))
    {
        return;
    }
    --mHolds;
    if (mHolds > 0)
    {
        return;
    }
    if (!mPausedByUser)
    {
        HandOverPausedRows();
    }
    if (mFinishAfterHold.has_value())
    {
        // Let the caller of this function finish its own work first, because the end of a stream does a lot.
        const bool cancelled = std::exchange(mFinishAfterHold, std::nullopt).value_or(false);
        QMetaObject::invokeMethod(this, [this, hold, cancelled] { Finish(hold, cancelled); }, Qt::QueuedConnection);
    }
}

bool QtStreamingLogSink::IsHeldBy(std::uint64_t hold) const noexcept
{
    return mHolds > 0 && mGeneration.load(std::memory_order_acquire) == hold;
}

uint64_t QtStreamingLogSink::DropCountSinceHold() const noexcept
{
    return PausedDropCount() - mDropCountAtHold;
}

void QtStreamingLogSink::HandOverPausedRows()
{
    // End the pause under the same lock that a batch needs to get into the buffer. A batch that arrives now is then
    // either in the buffer or goes to the queue, which is drained after the append below. The rows keep their order.
    std::vector<loglib::RowBatch> batches;
    {
        const std::scoped_lock lock(mPausedMutex);
        if (!mPaused.load(std::memory_order_acquire))
        {
            return;
        }
        // The worker may have put one more batch into the queue when the pause began. It is older than the buffer.
        batches = mPending.DrainAll();
        std::ranges::move(mPausedBatches, std::back_inserter(batches));
        mPausedBatches.clear();
        mPaused.store(false, std::memory_order_release);
    }
    if (!batches.empty())
    {
        mReceiver.AppendBatch(CoalesceLocked(std::move(batches)));
    }
}

bool QtStreamingLogSink::IsPaused() const noexcept
{
    return mPaused.load(std::memory_order_acquire);
}

size_t QtStreamingLogSink::PausedLineCount() const
{
    const std::scoped_lock lock(mPausedMutex);
    return PausedLineCountLocked();
}

uint64_t QtStreamingLogSink::PausedDropCount() const noexcept
{
    return mPausedDropCount.load(std::memory_order_acquire);
}

void QtStreamingLogSink::SetRetentionCap(size_t cap) noexcept
{
    mRetentionCap.store(cap, std::memory_order_release);
}

void QtStreamingLogSink::TrimPausedBufferTo(size_t maxBufferedLines)
{
    const std::scoped_lock lock(mPausedMutex);
    (void)DropOldestLocked(maxBufferedLines);
}

size_t QtStreamingLogSink::DropOldestLocked(size_t maxBufferedLines)
{
    const size_t total = PausedLineCountLocked();
    if (total <= maxBufferedLines)
    {
        return 0;
    }
    size_t toDrop = total - maxBufferedLines;
    size_t dropped = 0;
    // A key is announced only once. Its column has to appear even if the row that brought it is dropped.
    std::vector<std::string> droppedKeys;
    // Drop whole batches first, and then the start of the next one. A batch of a file is always dropped whole, because
    // its line offsets would no longer fit the lines. That can be more than needed.
    auto it = mPausedBatches.begin();
    while (it != mPausedBatches.end() && toDrop > 0)
    {
        const size_t rows = it->lines.size();
        const bool hasStaticContent = !it->localLineOffsets.empty();
        if (rows <= toDrop || hasStaticContent)
        {
            std::ranges::move(it->newKeys, std::back_inserter(droppedKeys));
            dropped += rows;
            toDrop = (toDrop > rows) ? toDrop - rows : 0;
            ++it;
        }
        else
        {
            it->lines.erase(it->lines.begin(), it->lines.begin() + static_cast<std::ptrdiff_t>(toDrop));
            it->firstLineNumber += toDrop;
            dropped += toDrop;
            toDrop = 0;
        }
    }
    if (it == mPausedBatches.end() && !droppedKeys.empty())
    {
        const loglib::RowBatch &last = mPausedBatches.back();
        loglib::RowBatch keysOnly;
        keysOnly.firstLineNumber = last.lastLineNumber;
        keysOnly.lastLineNumber = last.lastLineNumber;
        keysOnly.convertedTimeKeys = last.convertedTimeKeys;
        mPausedBatches.clear();
        mPausedBatches.push_back(std::move(keysOnly));
    }
    else
    {
        mPausedBatches.erase(mPausedBatches.begin(), it);
    }
    if (!droppedKeys.empty())
    {
        std::vector<std::string> &keys = mPausedBatches.front().newKeys;
        keys.insert(
            keys.begin(), std::make_move_iterator(droppedKeys.begin()), std::make_move_iterator(droppedKeys.end())
        );
    }
    return dropped;
}

std::optional<loglib::RowBatch> QtStreamingLogSink::TakePausedBuffer()
{
    std::vector<loglib::RowBatch> drained;
    {
        const std::scoped_lock lock(mPausedMutex);
        drained.swap(mPausedBatches);
        // The stream is ending, so it is no longer paused. Otherwise the stopped tab keeps reporting Paused.
        mPaused.store(false, std::memory_order_release);
        mPausedByUser = false;
    }
    if (drained.empty())
    {
        return std::nullopt;
    }
    return CoalesceLocked(std::move(drained));
}

loglib::KeyIndex &QtStreamingLogSink::Keys()
{
    return mReceiver.StreamKeys();
}

void QtStreamingLogSink::OnBatch(loglib::RowBatch batch)
{
    // While paused, route batches into the paused buffer instead of
    // posting them across threads, so the Qt event queue does not
    // become a third unbounded memory pool.
    if (mPaused.load(std::memory_order_acquire))
    {
        const size_t cap = mRetentionCap.load(std::memory_order_acquire);
        const std::scoped_lock lock(mPausedMutex);
        // Re-check under the lock; a concurrent Resume could have
        // already swapped the buffer out.
        if (mPaused.load(std::memory_order_acquire))
        {
            mPausedBatches.push_back(std::move(batch));
            // Limit the buffer alone. When the pause ends, LogModel::AppendBatch makes room for these rows among the
            // shown ones.
            if (cap != 0)
            {
                mPausedDropCount.fetch_add(DropOldestLocked(cap), std::memory_order_acq_rel);
            }
            return;
        }
    }

    // Wait here while the queue is full. Draining it on the GUI thread wakes the worker. If the parse is stopped
    // meanwhile, the batch is lost.
    if (!mPending.WaitEnqueue(std::move(batch)))
    {
        return;
    }
    // Queue one drain for all batches that arrive until it runs. It takes everything there is.
    if (!mDrainScheduled.exchange(true, std::memory_order_acq_rel))
    {
        const uint64_t gen = mGeneration.load(std::memory_order_acquire);
        QMetaObject::invokeMethod(this, [this, gen]() { DrainGeneration(gen); }, Qt::QueuedConnection);
    }
}

void QtStreamingLogSink::OnFinished(bool cancelled)
{
    mOnFinishedCalled.store(true, std::memory_order_release);
    const uint64_t gen = mGeneration.load(std::memory_order_acquire);
    QMetaObject::invokeMethod(this, [this, gen, cancelled] { Finish(gen, cancelled); }, Qt::QueuedConnection);
}

void QtStreamingLogSink::Finish(uint64_t gen, bool cancelled)
{
    if (mGeneration.load(std::memory_order_acquire) != gen)
    {
        return;
    }
    if (mHolds > 0)
    {
        // The end changes the columns and the values, so it has to wait like the rows.
        mFinishAfterHold = cancelled;
        return;
    }
    // No Resume can come after the end, so the rows of a pause go to the table now.
    if (auto rest = TakePausedBuffer())
    {
        mReceiver.AppendBatch(std::move(*rest));
    }
    mActive = false;
    mReceiver.EndStreaming(cancelled);
}

void QtStreamingLogSink::DrainGeneration(uint64_t gen)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (mGeneration.load(std::memory_order_acquire) != gen)
    {
        // The parse was dropped after this drain was queued. The queue and the flag belong to the next parse now.
        return;
    }
    // Clear the flag before taking the batches. A batch that arrives in between is either taken now or queues another
    // drain, so none is left behind. That drain may find nothing, which does no harm.
    mDrainScheduled.store(false, std::memory_order_release);
    auto batches = mPending.DrainAll();
    if (batches.empty())
    {
        return;
    }
    if (mHolds > 0)
    {
        // The worker had passed the check for a pause before Hold. These batches are older than the whole buffer.
        const std::scoped_lock lock(mPausedMutex);
        mPausedBatches.insert(
            mPausedBatches.begin(), std::make_move_iterator(batches.begin()), std::make_move_iterator(batches.end())
        );
        return;
    }
    mReceiver.AppendBatch(CoalesceLocked(std::move(batches)));
}

void QtStreamingLogSink::DrainNow()
{
    Q_ASSERT(QThread::currentThread() == thread());
    // Use the currently-live generation: this is the teardown
    // backstop, called only when the caller still considers the
    // session active.
    const uint64_t gen = mGeneration.load(std::memory_order_acquire);
    DrainGeneration(gen);
}

std::size_t QtStreamingLogSink::PendingCapacity() const noexcept
{
    return mPending.Capacity();
}

std::size_t QtStreamingLogSink::BatchesDroppedDuringShutdown() const noexcept
{
    return mPending.BatchesDroppedDuringShutdown();
}

loglib::RowBatch QtStreamingLogSink::CoalesceLocked(std::vector<loglib::RowBatch> batches)
{
    loglib::RowBatch out;
    if (batches.empty())
    {
        return out;
    }
    // Reserve the memory for all rows. A long pause can leave many batches.
    size_t lineRows = 0;
    size_t lineOffsetCount = 0;
    size_t errorCount = 0;
    size_t newKeyCount = 0;
    size_t multiLineSpanCount = 0;
    for (const auto &batch : batches)
    {
        lineRows += batch.lines.size();
        lineOffsetCount += batch.localLineOffsets.size();
        errorCount += batch.errors.size();
        newKeyCount += batch.newKeys.size();
        multiLineSpanCount += batch.multiLineSpans.size();
    }
    out.lines.reserve(lineRows);
    out.localLineOffsets.reserve(lineOffsetCount);
    out.errors.reserve(errorCount);
    out.newKeys.reserve(newKeyCount);
    out.multiLineSpans.reserve(multiLineSpanCount);
    out.firstLineNumber = batches.front().firstLineNumber;
    out.lastLineNumber = batches.back().lastLineNumber;
    // A parse only ever adds to the converted time keys, so the last batch lists those of all batches.
    out.convertedTimeKeys = batches.back().convertedTimeKeys;
    for (auto &batch : batches)
    {
        Q_ASSERT(std::ranges::includes(out.convertedTimeKeys, batch.convertedTimeKeys));
        std::ranges::move(batch.lines, std::back_inserter(out.lines));
        std::ranges::move(batch.localLineOffsets, std::back_inserter(out.localLineOffsets));
        std::ranges::move(batch.errors, std::back_inserter(out.errors));
        std::ranges::move(batch.newKeys, std::back_inserter(out.newKeys));
        // Span indices are absolute, so concatenation needs no rebasing.
        std::ranges::move(batch.multiLineSpans, std::back_inserter(out.multiLineSpans));
    }
    return out;
}

size_t QtStreamingLogSink::PausedLineCountLocked() const
{
    size_t total = 0;
    for (const auto &batch : mPausedBatches)
    {
        total += batch.lines.size();
    }
    return total;
}

} // namespace logapp
