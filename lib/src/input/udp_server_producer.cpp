#include "loglib/input/udp_server_producer.hpp"

#include "loglib/core/diagnostic_fields.hpp"
#include "loglib/core/error.hpp"
#include "loglib/input/internal/queued_producer_state.hpp"

#include <asio.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace loglib::internal
{

class UdpServerProducerImpl : public QueuedProducerState
{
public:
    explicit UdpServerProducerImpl(UdpServerProducer::Options options);
    ~UdpServerProducerImpl();

    UdpServerProducerImpl(const UdpServerProducerImpl &) = delete;
    UdpServerProducerImpl &operator=(const UdpServerProducerImpl &) = delete;
    UdpServerProducerImpl(UdpServerProducerImpl &&) = delete;
    UdpServerProducerImpl &operator=(UdpServerProducerImpl &&) = delete;

    void Stop() noexcept;
    [[nodiscard]] uint16_t BoundPort() const noexcept;
    [[nodiscard]] size_t DatagramCount() const noexcept;

private:
    /** Starts the next receive, whose handler starts the one after it. Runs on the I/O worker thread. */
    void StartReceive();

    UdpServerProducer::Options mOptions;

    /** Has the listen address bound, so it is assigned once the port is known. */
    jspdlog::json_logger mLog;

    /**
     * The bytes of the datagrams dropped for their size, which DroppedByteCount adds to the bytes dropped from a full
     * queue. Worker thread only.
     */
    size_t mTruncatedBytes = 0;

    asio::io_context mIoContext;
    asio::ip::udp::socket mSocket;

    /**
     * Reused for every receive. It is one byte longer than Options::maxDatagramBytes, so a datagram that fills
     * it is known to be too long even when the platform cuts it off without saying so.
     */
    std::vector<char> mRecvBuffer;
    asio::ip::udp::endpoint mPeerEndpoint;

    std::atomic<size_t> mDatagramCount{0};

    uint16_t mBoundPort = 0;

    std::thread mWorker;
};

UdpServerProducerImpl::UdpServerProducerImpl(UdpServerProducer::Options options)
    : QueuedProducerState(QueueFullPolicy::DropOldestLines, options.maxQueueBytes),
      mOptions(std::move(options)),
      mSocket(mIoContext),
      mRecvBuffer(mOptions.maxDatagramBytes + 1)
{
    asio::error_code ec;
    const asio::ip::address bindAddr = asio::ip::make_address(mOptions.bindAddress, ec);
    if (ec)
    {
        throw IoError("UdpServerProducer: invalid bind address '" + mOptions.bindAddress + "'", ec);
    }

    const asio::ip::udp::endpoint endpoint(bindAddr, mOptions.port);
    mSocket.open(endpoint.protocol(), ec);
    if (ec)
    {
        throw IoError("UdpServerProducer: socket open failed", ec);
    }
    // SO_REUSEADDR is left unset. On Linux it lets a second UDP socket bind a port that is in use and split the
    // datagrams, and on Windows it does the same. Without it a busy port fails to bind on every platform.
    mSocket.bind(endpoint, ec);
    if (ec)
    {
        throw IoError(
            "UdpServerProducer: bind failed for " + mOptions.bindAddress + ":" + std::to_string(mOptions.port), ec
        );
    }

    mBoundPort = mSocket.local_endpoint().port();
    mDisplayName = "udp://" + mOptions.bindAddress + ":" + std::to_string(mBoundPort);

    mLog = mOptions.logger.with({field::LISTEN, mDisplayName});
    mLog.info("listening");

    StartReceive();
    mWorker = std::thread([this] {
        // run() returns when no work is left, so the completion handler keeps work alive by arming the receive again.
        // On Stop() the socket is closed, which cancels the in-flight operations, and mIoContext.stop() breaks out
        // cleanly.
        try
        {
            mIoContext.run();
        }
        catch (...)
        {
            // The asio handlers in this file never throw. This is a defensive guard, so that a future change that does
            // throw makes the worker exit gracefully and does not terminate the process.
            mLog.error(std::current_exception(), "the network worker stopped on an exception");
        }
        if (mTruncatedBytes > 0)
        {
            mLog.warn({field::BYTES, mTruncatedBytes}, "datagrams truncated");
        }
        mLog.info({field::DROPPED_BYTES, DroppedByteCount()}, "stopped listening");
        mWorkerExited.store(true, std::memory_order_release);
        mCv.notify_all();
    });
}

UdpServerProducerImpl::~UdpServerProducerImpl()
{
    Stop();
    if (mWorker.joinable())
    {
        mWorker.join();
    }
}

/**
 * asio::io_context::stop() may throw in rare error paths. The function is noexcept by the producer contract, and the
 * catch block below is the safety net.
 */
// NOLINTNEXTLINE(bugprone-exception-escape)
void UdpServerProducerImpl::Stop() noexcept
{
    if (mStopRequested.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }

    // Close the socket from the worker thread, to avoid races between the running async_receive_from and the
    // destructor. The close cancels the in-flight receive with operation_aborted. The completion handler sees
    // mStopRequested and does not arm again, so the work count of the io_context drops to zero and run() returns by
    // itself. mIoContext.stop() is deliberately not called, because it would abandon the posted close handler and leave
    // the close in the destructor to clean up.
    try
    {
        asio::post(mIoContext, [this] {
            asio::error_code ec;
            mSocket.close(ec);
        });
    }
    catch (...)
    {
        // asio::post can theoretically throw on allocator failure. A hard stop is the safety net, so that the producer
        // always ends.
        mLog.error(std::current_exception(), "posting the stop failed, stopping hard");
        mIoContext.stop();
    }
    WakeWaiters();
}

uint16_t UdpServerProducerImpl::BoundPort() const noexcept
{
    return mBoundPort;
}

size_t UdpServerProducerImpl::DatagramCount() const noexcept
{
    return mDatagramCount.load(std::memory_order_acquire);
}

void UdpServerProducerImpl::StartReceive()
{
    if (mStopRequested.load(std::memory_order_acquire))
    {
        return;
    }
    mSocket.async_receive_from(
        asio::buffer(mRecvBuffer.data(), mRecvBuffer.size()),
        mPeerEndpoint,
        [this](const asio::error_code &ec, std::size_t bytes) {
            if (mStopRequested.load(std::memory_order_acquire))
            {
                return;
            }
            if (ec == asio::error::message_size || (!ec && bytes > mOptions.maxDatagramBytes))
            {
                // The datagram is longer than the limit and was cut off. Delivering the cut part would give the parser
                // a partial line, so the whole datagram is dropped and counted.
                const size_t dropped = std::max<size_t>(bytes, mRecvBuffer.size());
                mTruncatedBytes += dropped;
                mDroppedByteCount.fetch_add(dropped, std::memory_order_acq_rel);
                mDatagramCount.fetch_add(1, std::memory_order_acq_rel);
                StartReceive();
                return;
            }
            if (ec)
            {
                // EOF semantics for UDP: most errors are benign, such as operation_aborted on close and the
                // connection_refused that Windows derives from ICMP. Arm the receive again unless the producer is
                // shutting down. It keeps running through transient errors, so a single corrupt sender cannot wedge the
                // stream.
                if (ec != asio::error::operation_aborted)
                {
                    mLog.debug(ec, "receiving a datagram failed");
                    StartReceive();
                }
                return;
            }
            if (bytes > 0)
            {
                // A datagram is one or more whole lines, so a missing final newline is added. When the queue is
                // full, the oldest lines are dropped and counted.
                // The count goes up first, so a reader that has the bytes also sees them counted.
                mDatagramCount.fetch_add(1, std::memory_order_acq_rel);
                AppendFromWorker(std::string_view(mRecvBuffer.data(), bytes), /*terminateLine=*/true);
                MarkRunning();
            }
            StartReceive();
        }
    );
}

} // namespace loglib::internal

namespace loglib
{

UdpServerProducer::UdpServerProducer(Options options)
    // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDelete): Asio win_thread false positive under MSVC headers.
    : mImpl(std::make_unique<internal::UdpServerProducerImpl>(std::move(options)))
{
}

UdpServerProducer::~UdpServerProducer() = default;

size_t UdpServerProducer::Read(std::span<char> buffer)
{
    return mImpl->Read(buffer);
}

void UdpServerProducer::WaitForBytes(std::chrono::milliseconds timeout)
{
    mImpl->WaitForBytes(timeout);
}

void UdpServerProducer::Stop() noexcept
{
    mImpl->Stop();
}

bool UdpServerProducer::IsClosed() const noexcept
{
    return mImpl->IsClosed();
}

std::string UdpServerProducer::DisplayName() const
{
    return mImpl->DisplayName();
}

void UdpServerProducer::SetStatusCallback(const std::function<void(SourceStatus)> &callback)
{
    mImpl->SetStatusCallback(callback);
}

uint16_t UdpServerProducer::BoundPort() const noexcept
{
    return mImpl->BoundPort();
}

size_t UdpServerProducer::DatagramCount() const noexcept
{
    return mImpl->DatagramCount();
}

size_t UdpServerProducer::DroppedByteCount() const noexcept
{
    return mImpl->DroppedByteCount();
}

} // namespace loglib
