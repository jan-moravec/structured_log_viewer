/**
 * @brief Shared state and reader-side methods of the producers that queue bytes from a worker thread.
 *
 * The TCP, UDP and standard input producers collect bytes on a worker thread and hand them to a reader through a locked
 * byte queue. The reader-side calls (read, wait, closed check, display name), the dropped byte count and the status
 * callback behave the same for all of them, so they live here. So does the rule for a full queue, which each producer
 * picks when it is built: a network producer drops the oldest lines, because its sender must never be blocked, and
 * standard input waits for the reader, because a pipe blocks its writer and nothing has to be lost. A producer derives
 * from this class, appends through AppendFromWorker, and sets the stop and worker-exited flags.
 *
 * This is part of the input module.
 */
#pragma once

#include "loglib/core/bytes_producer.hpp"
#include "loglib/input/internal/line_bytes_queue.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

namespace loglib::internal
{

/** @brief The display name of a network listener. An IPv6 address gets brackets, so the port stays readable. */
[[nodiscard]] inline std::string ListenerName(std::string_view scheme, std::string_view address, std::uint16_t port)
{
    const bool ipv6 = address.contains(':');
    std::string name(scheme);
    name.append(ipv6 ? "[" : "").append(address).append(ipv6 ? "]:" : ":").append(std::to_string(port));
    return name;
}

/** @brief What AppendFromWorker does when the bytes do not fit under the queue limit. */
enum class QueueFullPolicy
{
    /** @brief Drop the oldest whole lines and count them in DroppedByteCount. The worker never waits. */
    DropOldestLines,

    /** @brief Block the worker until the reader makes room or a stop is requested. Nothing is dropped. */
    WaitForReader,
};

class QueuedProducerState
{
public:
    QueuedProducerState(const QueuedProducerState &) = delete;
    QueuedProducerState &operator=(const QueuedProducerState &) = delete;
    QueuedProducerState(QueuedProducerState &&) = delete;
    QueuedProducerState &operator=(QueuedProducerState &&) = delete;

    /** @brief Moves up to buffer.size() queued bytes into buffer and returns how many were moved. */
    size_t Read(std::span<char> buffer)
    {
        if (buffer.empty())
        {
            return 0;
        }
        size_t got = 0;
        {
            const std::scoped_lock lock(mMutex);
            got = mReadyBuffer.Read(buffer);
        }
        if (got != 0 && mQueueFullPolicy == QueueFullPolicy::WaitForReader)
        {
            mSpaceAvailable.notify_all();
        }
        return got;
    }

    /**
     * @brief Blocks until bytes are queued, the producer stops, or the timeout passes. A zero timeout returns at once.
     */
    void WaitForBytes(std::chrono::milliseconds timeout)
    {
        if (timeout.count() <= 0)
        {
            return;
        }
        std::unique_lock<std::mutex> lock(mMutex);
        mCv.wait_for(lock, timeout, [&] {
            return !mReadyBuffer.Empty() || mStopRequested.load(std::memory_order_acquire) ||
                   mWorkerExited.load(std::memory_order_acquire);
        });
    }

    /** @brief True once the worker thread has exited and every queued byte has been read. */
    [[nodiscard]] bool IsClosed() const noexcept
    {
        if (!mWorkerExited.load(std::memory_order_acquire))
        {
            return false;
        }
        const std::scoped_lock lock(mMutex);
        return mReadyBuffer.Empty();
    }

    [[nodiscard]] std::string DisplayName() const
    {
        return mDisplayName;
    }

    /** @brief Bytes dropped because the queue was full or, where the producer counts them, a line was too long. */
    [[nodiscard]] size_t DroppedByteCount() const noexcept
    {
        return mDroppedByteCount.load(std::memory_order_acquire);
    }

    /** @brief Installs the status callback and immediately reports the current status to it. */
    void SetStatusCallback(const std::function<void(SourceStatus)> &callback)
    {
        std::function<void(SourceStatus)> snapshot;
        SourceStatus current{};
        {
            const std::scoped_lock lock(mCallbackMutex);
            mStatusCallback = callback;
            snapshot = mStatusCallback;
            current = mLastReportedStatus;
        }
        if (snapshot)
        {
            snapshot(current);
        }
    }

protected:
    /** @brief A maxQueueBytes of zero turns the limit off, so the queue never drops and never waits. */
    QueuedProducerState(QueueFullPolicy policy, size_t maxQueueBytes) noexcept
        : mQueueFullPolicy(policy), mMaxQueueBytes(maxQueueBytes)
    {
    }

    ~QueuedProducerState() = default;

    /**
     * @brief Appends bytes from the worker thread under the queue limit and wakes the reader.
     *
     * With terminateLine, a newline is added when the bytes do not end with one, so the reader always sees whole lines.
     * When the bytes do not fit, DropOldestLines drops the oldest whole lines first, and WaitForReader blocks until the
     * reader has made room. A queue that is empty takes any number of bytes, so a chunk larger than the limit cannot
     * block forever. Returns false, with nothing appended, when a stop was requested while waiting.
     */
    bool AppendFromWorker(std::string_view bytes, bool terminateLine = false)
    {
        if (bytes.empty())
        {
            return true;
        }
        const bool addNewline = terminateLine && bytes.back() != '\n';
        const size_t total = bytes.size() + (addNewline ? 1 : 0);
        {
            std::unique_lock<std::mutex> lock(mMutex);
            size_t dropCap = mMaxQueueBytes;
            if (mQueueFullPolicy == QueueFullPolicy::WaitForReader)
            {
                mSpaceAvailable.wait(lock, [&] {
                    return mMaxQueueBytes == 0 || mReadyBuffer.Empty() ||
                           mReadyBuffer.Size() + total <= mMaxQueueBytes ||
                           mStopRequested.load(std::memory_order_acquire);
                });
                if (mStopRequested.load(std::memory_order_acquire))
                {
                    return false;
                }
                dropCap = 0;
            }
            mReadyBuffer.Append(bytes, dropCap, mDroppedByteCount);
            if (addNewline)
            {
                mReadyBuffer.Append(std::string_view("\n"), dropCap, mDroppedByteCount);
            }
        }
        mCv.notify_all();
        return true;
    }

    /**
     * @brief Wakes every thread waiting for bytes or for room. Stop calls it after setting the stop flag.
     *
     * It takes the lock once before notifying, so a waiter that checked the stop flag just before it was set cannot
     * miss the wake.
     */
    void WakeWaiters()
    {
        {
            const std::scoped_lock lock(mMutex);
        }
        mCv.notify_all();
        mSpaceAvailable.notify_all();
    }

    /** @brief Moves the status from Waiting to Running once, on the first real traffic, and notifies the callback. */
    void MarkRunning()
    {
        std::function<void(SourceStatus)> callback;
        {
            const std::scoped_lock lock(mCallbackMutex);
            if (mLastReportedStatus == SourceStatus::Running)
            {
                return;
            }
            mLastReportedStatus = SourceStatus::Running;
            callback = mStatusCallback;
        }
        if (callback)
        {
            callback(SourceStatus::Running);
        }
    }

    /**
     * @brief The derived producers lock and read this state directly from their worker threads, so the members are
     * protected rather than private.
     */
    // NOLINTBEGIN(misc-non-private-member-variables-in-classes,cppcoreguidelines-non-private-member-variables-in-classes)
    std::string mDisplayName;

    mutable std::mutex mMutex;
    std::condition_variable mCv;
    LineBytesQueue mReadyBuffer;
    std::atomic<size_t> mDroppedByteCount{0};

    std::atomic<bool> mStopRequested{false};
    std::atomic<bool> mWorkerExited{false};

    mutable std::mutex mCallbackMutex;
    std::function<void(SourceStatus)> mStatusCallback;
    SourceStatus mLastReportedStatus = SourceStatus::Waiting;
    // NOLINTEND(misc-non-private-member-variables-in-classes,cppcoreguidelines-non-private-member-variables-in-classes)

private:
    const QueueFullPolicy mQueueFullPolicy;
    const size_t mMaxQueueBytes;

    /** @brief Signals the worker that the reader took bytes, for the WaitForReader policy. */
    std::condition_variable mSpaceAvailable;
};

} // namespace loglib::internal
