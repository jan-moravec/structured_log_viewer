/**
 * @brief A BytesProducer over a string, and helpers that read a producer until a test has what it waits for.
 *
 * InMemoryBytesProducer feeds bytes to a stream parser without a socket or a file. The tests of the stdin, tailing, TCP
 * and UDP producers all need to collect what a producer delivers within a time budget. DrainUntil does that for any
 * producer with a stop condition on the bytes read so far, and DrainBytes covers the common case of waiting for a
 * number of bytes.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/core/bytes_producer.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace loglib_test
{

/**
 * @brief Serves a string through the BytesProducer interface, optionally in chunks of chunkSize bytes.
 *
 * Parser and detection tests use it to feed bytes without a socket or a file. By default the stream ends after the last
 * byte, and WaitForBytes returns at once because the bytes are always there. With Ending::OnStop the stream stays open
 * until Stop, which models a live source that is idle. Then WaitForBytes blocks until Append, Stop or the timeout, and
 * WaitCalls counts the calls so a test can wait until the reader is parked in a wait.
 */
class InMemoryBytesProducer final : public loglib::BytesProducer
{
public:
    /** @brief When the stream reports that it is closed. */
    enum class Ending : std::uint8_t
    {
        /** @brief After the last byte was read. */
        AfterLastByte,
        /** @brief Only after Stop. */
        OnStop,
    };

    /** @brief Serves the bytes, chunkSize at most per read, and ends as the ending says. */
    explicit InMemoryBytesProducer(
        std::string bytes, std::size_t chunkSize = std::string::npos, Ending ending = Ending::AfterLastByte
    )
        : mBytes(std::move(bytes)), mChunkSize(chunkSize), mEnding(ending)
    {
    }

    std::size_t Read(std::span<char> buffer) override
    {
        const std::scoped_lock lock(mLock);
        if (mStopped)
        {
            return 0;
        }
        const std::size_t give = std::min({mBytes.size() - mCursor, buffer.size(), mChunkSize});
        std::copy_n(mBytes.data() + mCursor, give, buffer.data());
        mCursor += give;
        return give;
    }

    void WaitForBytes(std::chrono::milliseconds timeout) override
    {
        std::unique_lock lock(mLock);
        ++mWaitCalls;
        mCv.wait_for(lock, timeout, [&] { return mStopped || mCursor < mBytes.size() || ClosedLocked(); });
    }

    void Stop() noexcept override
    {
        {
            const std::scoped_lock lock(mLock);
            mStopped = true;
        }
        mCv.notify_all();
    }

    [[nodiscard]] bool IsClosed() const noexcept override
    {
        const std::scoped_lock lock(mLock);
        return mStopped || ClosedLocked();
    }

    [[nodiscard]] std::string DisplayName() const override
    {
        return "in-memory";
    }

    /** @brief Makes more bytes readable and wakes a reader parked in WaitForBytes. */
    void Append(std::string_view more)
    {
        {
            const std::scoped_lock lock(mLock);
            mBytes.append(more);
        }
        mCv.notify_all();
    }

    /** @brief Ends the stream after the bytes appended so far, as the default ending does. */
    void Finish()
    {
        {
            const std::scoped_lock lock(mLock);
            mEnding = Ending::AfterLastByte;
        }
        mCv.notify_all();
    }

    /** @brief How many times WaitForBytes was called. */
    [[nodiscard]] std::size_t WaitCalls() const
    {
        const std::scoped_lock lock(mLock);
        return mWaitCalls;
    }

private:
    [[nodiscard]] bool ClosedLocked() const noexcept
    {
        return mEnding == Ending::AfterLastByte && mCursor >= mBytes.size();
    }

    mutable std::mutex mLock;
    std::condition_variable mCv;
    std::string mBytes;
    std::size_t mChunkSize;
    Ending mEnding;
    std::size_t mCursor = 0;
    std::size_t mWaitCalls = 0;
    bool mStopped = false;
};

/**
 * @brief Reads from a producer until done returns true for the bytes read so far, the producer closes or the budget
 * runs out, and returns the bytes.
 *
 * Between empty reads it waits in WaitForBytes for at most wait, so an idle producer costs no CPU.
 */
template <typename Done>
[[nodiscard]] std::string DrainUntil(
    loglib::BytesProducer &producer,
    std::chrono::milliseconds budget,
    Done done,
    std::chrono::milliseconds wait = std::chrono::milliseconds{25}
)
{
    std::string bytes;
    std::array<char, 4096> chunk{};
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (!done(std::as_const(bytes)) && std::chrono::steady_clock::now() < deadline)
    {
        const std::size_t got = producer.Read(std::span<char>(chunk));
        if (got > 0)
        {
            bytes.append(chunk.data(), got);
            continue;
        }
        if (producer.IsClosed())
        {
            // Bytes may have been queued just before the close, so read once more.
            for (std::size_t tail = producer.Read(std::span<char>(chunk)); tail != 0;
                 tail = producer.Read(std::span<char>(chunk)))
            {
                bytes.append(chunk.data(), tail);
            }
            break;
        }
        producer.WaitForBytes(wait);
    }
    return bytes;
}

/** @brief Reads until at least target bytes arrived, as DrainUntil does. */
[[nodiscard]] inline std::string DrainBytes(
    loglib::BytesProducer &producer, std::size_t target, std::chrono::milliseconds budget
)
{
    return DrainUntil(producer, budget, [target](const std::string &bytes) { return bytes.size() >= target; });
}

} // namespace loglib_test
