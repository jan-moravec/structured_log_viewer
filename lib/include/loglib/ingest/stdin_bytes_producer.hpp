/**
 * @brief Byte producer that reads standard input.
 *
 * StdinBytesProducer feeds a piped log into the same streaming path as a tailed file. Reading happens on a worker
 * thread so the caller never blocks, and end of input is final: there is nothing to rotate or recover. It is used when
 * the program is started with a pipe.
 *
 * This is part of the ingest module.
 */
#pragma once

#include "loglib/core/bytes_producer.hpp"

#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <string>

namespace loglib
{

namespace internal
{
class StdinBytesProducerImpl; // pimpl forward decl
struct StdinBytesProducerTestAccess;
} // namespace internal

/**
 * @brief A BytesProducer that reads the process's standard input.
 *
 * It serves piped input such as a command line tool started with a pipe. Bytes flow one way and the end of input is
 * final, so unlike TailingBytesProducer there is nothing to rotate or recover.
 *
 * - A worker thread reads from a duplicate of the standard input handle, so the original handle stays untouched. Stop
 *   closes the duplicate, which wakes a read that is blocked.
 * - Each read takes up to readChunkBytes. The bytes go into the same kind of queue the network producers use, and Read
 * takes them from there.
 * - When maxQueueBytes are queued, the worker waits until the reader takes some. The writer of the pipe then blocks, as
 * a pipe does when its reader is slow, and no byte is lost.
 * - WaitForBytes sleeps until the worker adds bytes or reaches the end of input.
 * - IsClosed is true once the worker has stopped, at the end of input or after Stop, and every queued byte has been
 * read.
 * - Stop wakes the worker, joins it and closes the duplicate. Bytes still queued can be read afterwards. It is safe to
 * call twice and from any thread.
 * - Format detection happens before the producer is used. The caller peeks with StdinPeek and hands those bytes to the
 *   parser through StreamLineSource::UnreadBytes, so the producer only delivers the bytes that come after the peek.
 */
class StdinBytesProducer final : public BytesProducer
{
public:
    /** @brief The default size of one read, 64 KiB, the same as the default read size of TailingBytesProducer. */
    static constexpr std::size_t DEFAULT_READ_CHUNK_BYTES = 64UZ * 1024UZ;

    /** @brief Settings, mostly for tests. */
    struct Options
    {
        /** @brief How many bytes one read takes. */
        std::size_t readChunkBytes = DEFAULT_READ_CHUNK_BYTES;

        /**
         * @brief How many unread bytes the queue holds before the worker waits for the reader. Zero turns the limit
         * off.
         *
         * A single read larger than the limit is still queued once the queue is empty, so the worker cannot wait
         * forever.
         */
        std::size_t maxQueueBytes = DEFAULT_MAX_QUEUE_BYTES;

        /** @brief The name DisplayName returns. Tests change it to tell several producers apart. */
        std::string displayName = "<stdin>";
    };

    /**
     * @brief Starts the worker thread.
     *
     * The handle of standard input is duplicated first, so reads in the worker cannot race with other code that still
     * uses standard input. Throws IoError if duplicating fails.
     */
    StdinBytesProducer();
    explicit StdinBytesProducer(Options options);

    ~StdinBytesProducer() override;

    StdinBytesProducer(const StdinBytesProducer &) = delete;
    StdinBytesProducer &operator=(const StdinBytesProducer &) = delete;
    StdinBytesProducer(StdinBytesProducer &&) = delete;
    StdinBytesProducer &operator=(StdinBytesProducer &&) = delete;

    std::size_t Read(std::span<char> buffer) override;

    void WaitForBytes(std::chrono::milliseconds timeout) override;

    void Stop() noexcept override;

    [[nodiscard]] bool IsClosed() const noexcept override;

    [[nodiscard]] std::string DisplayName() const override;

    /** @brief Always zero: standard input waits for the reader instead of dropping bytes, and it has no line limit. */
    [[nodiscard]] std::size_t DroppedByteCount() const noexcept override;

private:
    friend struct internal::StdinBytesProducerTestAccess;

    /**
     * @brief Constructor for tests. It reads from the given handle, a HANDLE on Windows or a file descriptor cast to a
     * pointer elsewhere. The producer owns the handle and closes it on Stop.
     */
    struct FromRawTag
    {
    };
    StdinBytesProducer(FromRawTag, void *opaqueHandle, Options options);

    std::unique_ptr<internal::StdinBytesProducerImpl> mImpl;
};

} // namespace loglib
