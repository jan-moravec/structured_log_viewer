/**
 * @brief The queue between a parse worker and the GUI thread.
 *
 * QtStreamingLogSink puts parsed batches in on the worker thread and takes them out on the GUI thread. The queue has no
 * Qt in it, so it can be tested alone.
 */
#pragma once

#include <loglib/core/row_batch.hpp>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <iterator>
#include <mutex>
#include <utility>
#include <vector>

namespace logapp
{

/**
 * @brief Holds a limited number of batches from one worker for the GUI thread.
 *
 * The worker waits in WaitEnqueue while the queue is full, which slows the whole parse down to the pace of the GUI. The
 * GUI thread never waits. It takes everything there is with DrainAll.
 *
 * NotifyStop wakes a waiting worker. The queue has its own flag for that, because loglib::StopToken cannot call back
 * when a stop is requested.
 */
class BoundedBatchQueue
{
public:
    explicit BoundedBatchQueue(std::size_t capacity)
        : mCapacity(capacity == 0 ? 1 : capacity)
    {
    }

    BoundedBatchQueue(const BoundedBatchQueue &) = delete;
    BoundedBatchQueue &operator=(const BoundedBatchQueue &) = delete;
    BoundedBatchQueue(BoundedBatchQueue &&) = delete;
    BoundedBatchQueue &operator=(BoundedBatchQueue &&) = delete;
    ~BoundedBatchQueue() = default;

    /**
     * @brief Adds a batch, waiting for room if the queue is full. Worker thread.
     *
     * After NotifyStop it no longer waits, but it still adds a batch if there is room. The parser hands over its last
     * batches after a stop, and those rows should reach the table.
     *
     * @return False if the queue was stopped while full. The batch is then lost and counted in
     * BatchesDroppedDuringShutdown.
     */
    bool WaitEnqueue(loglib::RowBatch batch)
    {
        std::unique_lock<std::mutex> lock(mMtx);
        mNotFull.wait(lock, [this] { return mStopped || mItems.size() < mCapacity; });
        if (mItems.size() < mCapacity)
        {
            mItems.push_back(std::move(batch));
            return true;
        }
        // The batch is lost. Count it, so the user can be told that some rows are missing.
        mDroppedDuringShutdown.fetch_add(1, std::memory_order_acq_rel);
        return false;
    }

    /** @brief Takes every waiting batch and wakes a waiting worker. GUI thread. */
    [[nodiscard]] std::vector<loglib::RowBatch> DrainAll()
    {
        std::vector<loglib::RowBatch> out;
        {
            const std::scoped_lock<std::mutex> lock(mMtx);
            out.reserve(mItems.size());
            std::move(mItems.begin(), mItems.end(), std::back_inserter(out));
            mItems.clear();
        }
        mNotFull.notify_one();
        return out;
    }

    /** @brief Wakes a waiting worker and lets no later call wait, until Reset. */
    void NotifyStop()
    {
        {
            const std::scoped_lock<std::mutex> lock(mMtx);
            mStopped = true;
        }
        mNotFull.notify_all();
    }

    /**
     * @brief Empties the queue and prepares it for another parse.
     *
     * Call it on the GUI thread after the previous worker has ended. It also sets the count of lost batches back to
     * zero.
     */
    void Reset()
    {
        const std::scoped_lock<std::mutex> lock(mMtx);
        mItems.clear();
        mStopped = false;
        mDroppedDuringShutdown.store(0, std::memory_order_release);
    }

    [[nodiscard]] std::size_t SizeApprox() const
    {
        const std::scoped_lock<std::mutex> lock(mMtx);
        return mItems.size();
    }

    [[nodiscard]] std::size_t Capacity() const noexcept
    {
        return mCapacity;
    }

    /**
     * @brief The number of batches lost since Reset because the queue was full at the stop.
     *
     * The GUI uses it to warn that rows are missing. It takes no lock.
     */
    [[nodiscard]] std::size_t BatchesDroppedDuringShutdown() const noexcept
    {
        return mDroppedDuringShutdown.load(std::memory_order_acquire);
    }

private:
    mutable std::mutex mMtx;
    std::condition_variable mNotFull;
    std::deque<loglib::RowBatch> mItems;
    std::size_t mCapacity;
    bool mStopped = false;
    std::atomic<std::size_t> mDroppedDuringShutdown{0};
};

} // namespace logapp
