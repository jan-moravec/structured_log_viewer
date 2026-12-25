#include "loglib/input/stdin_bytes_producer.hpp"
#include "loglib/input/internal/stdin_bytes_producer_test_access.hpp"

#include "loglib/core/diagnostic_fields.hpp"
#include "loglib/core/error.hpp"
#include "loglib/input/internal/queued_producer_state.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

namespace loglib
{

namespace
{

#ifdef _WIN32
using NativeHandle = HANDLE;
const NativeHandle INVALID_NATIVE = nullptr;
#else
using NativeHandle = int;
constexpr NativeHandle INVALID_NATIVE = -1;
#endif

bool IsValidNative(NativeHandle h) noexcept
{
#ifdef _WIN32
    return h != nullptr && h != INVALID_HANDLE_VALUE;
#else
    return h >= 0;
#endif
}

void CloseNative(NativeHandle h) noexcept
{
    if (!IsValidNative(h))
    {
        return;
    }
#ifdef _WIN32
    ::CloseHandle(h);
#else
    ::close(h);
#endif
}

/** Duplicates standard input, so Stop can close the copy without touching the process's own handle. Throws IoError. */
NativeHandle DuplicateStdin()
{
#ifdef _WIN32
    auto *const stdinHandle = ::GetStdHandle(STD_INPUT_HANDLE);
    if (stdinHandle == INVALID_HANDLE_VALUE || stdinHandle == nullptr)
    {
        throw IoError("StdinBytesProducer: GetStdHandle(STD_INPUT_HANDLE) failed");
    }
    HANDLE dup = nullptr;
    auto *const currentProc = ::GetCurrentProcess();
    if (::DuplicateHandle(
            currentProc,
            stdinHandle,
            currentProc,
            &dup,
            /*dwDesiredAccess=*/0,
            /*bInheritHandle=*/FALSE,
            DUPLICATE_SAME_ACCESS
        ) == 0)
    {
        throw IoError("StdinBytesProducer: DuplicateHandle(stdin) failed");
    }
    return dup;
#else
    const int dup = ::dup(STDIN_FILENO);
    if (dup < 0)
    {
        throw IoError("StdinBytesProducer: dup(STDIN_FILENO) failed");
    }
    return dup;
#endif
}

/** Reads from the handle into the buffer, and blocks. Returns the bytes read, 0 at the end of input, or -1 on an error.
 */
long long ReadNative(NativeHandle handle, char *buffer, std::size_t size)
{
#ifdef _WIN32
    DWORD got = 0;
    if (::ReadFile(handle, buffer, static_cast<DWORD>(size), &got, nullptr) == 0)
    {
        const DWORD err = ::GetLastError();
        // Stop() closed the dup out from under us; treat as EOF.
        if (err == ERROR_BROKEN_PIPE || err == ERROR_INVALID_HANDLE || err == ERROR_OPERATION_ABORTED)
        {
            return 0;
        }
        return -1;
    }
    return static_cast<long long>(got);
#else
    for (;;)
    {
        const ::ssize_t got = ::read(handle, buffer, size);
        if (got >= 0)
        {
            return static_cast<long long>(got);
        }
        if (errno == EINTR)
        {
            continue;
        }
        // Stop() closed the duplicate, so read returns -1 with EBADF. Treat it as EOF for consumers.
        if (errno == EBADF)
        {
            return 0;
        }
        return -1;
    }
#endif
}

#ifndef _WIN32
/**
 * Makes the self-pipe, a pair of descriptors that wakes the worker's blocking poll without closing the input out from
 * under a concurrent read. Both ends close on exec, and the write end does not block, so Stop never waits on a full
 * pipe. Throws IoError, so the constructor never leaves the object half built.
 */
void MakeSelfPipe(int fds[2])
{
    if (::pipe(fds) != 0)
    {
        throw IoError("StdinBytesProducer: pipe() (wake) failed");
    }
    // fcntl is a variadic POSIX API, and the vararg check of cppcoreguidelines has no non-variadic alternative here.
    // The NOLINTs are per call to keep the intent obvious at each site.
    const int readFlags = ::fcntl(fds[0], F_GETFD, 0); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
    if (readFlags >= 0)
    {
        ::fcntl(fds[0], F_SETFD, readFlags | FD_CLOEXEC); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
    }
    const int writeFlags = ::fcntl(fds[1], F_GETFD, 0); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
    if (writeFlags >= 0)
    {
        ::fcntl(fds[1], F_SETFD, writeFlags | FD_CLOEXEC); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
    }
    const int writeStatus = ::fcntl(fds[1], F_GETFL, 0); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
    if (writeStatus >= 0)
    {
        ::fcntl(fds[1], F_SETFL, writeStatus | O_NONBLOCK); // NOLINT(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
    }
}
#endif

} // namespace

namespace internal
{

/**
 * The worker and platform handling of StdinBytesProducer. The queue, the reader-side calls and the closed state
 * come from QueuedProducerState, which waits for the reader when the queue is full, so a pipe never loses a byte.
 */
class StdinBytesProducerImpl : public QueuedProducerState
{
public:
    StdinBytesProducerImpl(NativeHandle handle, StdinBytesProducer::Options options)
        : QueuedProducerState(QueueFullPolicy::WaitForReader, options.maxQueueBytes),
          mLog(options.logger.with({field::INPUT, "-"})),
          mHandle(handle),
          mReadChunkBytes(options.readChunkBytes)
    {
        mDisplayName = std::move(options.displayName);
        if (!IsValidNative(mHandle))
        {
            throw IoError("StdinBytesProducer: invalid native handle");
        }
#ifndef _WIN32
        // The self-pipe wake descriptors are set up before the worker starts. Stop() writes a byte to mWakeWrite to
        // unblock the poll of the worker. The input descriptor is closed only once the worker has fully exited, which
        // avoids the POSIX data race between a concurrent close(fd) and read(fd) that TSan correctly flags on the
        // descriptor table.
        int wakeFds[2] = {-1, -1};
        MakeSelfPipe(wakeFds);
        mWakeRead = wakeFds[0];
        mWakeWrite = wakeFds[1];
#endif
        mLog.info("reading standard input");
        mWorker = std::thread([this] { WorkerMain(); });
    }

    ~StdinBytesProducerImpl()
    {
        Stop();
    }

    StdinBytesProducerImpl(const StdinBytesProducerImpl &) = delete;
    StdinBytesProducerImpl &operator=(const StdinBytesProducerImpl &) = delete;
    StdinBytesProducerImpl(StdinBytesProducerImpl &&) = delete;
    StdinBytesProducerImpl &operator=(StdinBytesProducerImpl &&) = delete;

    void Stop() noexcept
    {
        bool expected = false;
        if (!mStopRequested.compare_exchange_strong(expected, true))
        {
            // Another thread already won the compare-and-swap and is driving, or has driven, the cancel and join
            // sequence. std::thread::join is not safe from several threads, because a second join on the same handle is
            // undefined behavior, so mWorker must not be touched here. Instead park on the mStopFinished latch, which
            // the winner sets under mStopFinishedLock after mWorker.join() returns.
            //
            // A re-entrant call from the worker thread itself, for example Stop() from WorkerMain through a chained
            // owner destructor, never reaches the latch, because it would deadlock on itself. Return immediately in
            // that case. The winner sees mStopFinished once the worker function returns.
            if (std::this_thread::get_id() == mWorker.get_id())
            {
                return;
            }
            std::unique_lock<std::mutex> lock(mStopFinishedLock);
            mStopFinishedCv.wait(lock, [this] { return mStopFinished.load(std::memory_order_acquire); });
            return;
        }

        // Unblock the worker so that it sees mStopRequested and returns. A worker that waits for room in the queue is
        // woken by WakeWaiters below. One that is blocked in a read is woken as follows.
        //
        // Windows: CloseHandle while another thread is inside ReadFile on that handle is undefined behavior, and the
        // reader may hang forever. Use CancelIoEx to abort the pending I/O, join the worker, then close.
        //
        // POSIX: close(fd) while another thread is inside read(fd) is a documented data race on the descriptor table.
        // TSan flags it, and only modern Linux guarantees that the kernel unblocks the read, not macOS, BSD or older
        // kernels. Wake the worker through a self-pipe instead. It polls mHandle and mWakeRead between reads, sees the
        // wake byte, leaves the loop and returns cleanly, and close(mHandle) runs only after the worker has joined.
#ifdef _WIN32
        NativeHandle handleSnapshot = INVALID_NATIVE;
#endif
#ifdef _WIN32
        {
            const std::scoped_lock lock(mMutex);
            handleSnapshot = mHandle;
        }
#endif
        WakeWaiters();

#ifdef _WIN32
        if (IsValidNative(handleSnapshot))
        {
            ::CancelIoEx(handleSnapshot, nullptr);
        }
#else
        // Post a wake byte through the self-pipe. Retry on EINTR. EAGAIN means that a wake byte is already buffered and
        // the worker will see it on its next poll. Any other error means that the pipe is unusable. Fall through:
        // mStopRequested is already set, so the worker still exits on its next iteration once the current read
        // unblocks.
        for (;;)
        {
            const char b = 0;
            const ::ssize_t rc = ::write(mWakeWrite, &b, 1);
            if (rc == 1)
            {
                break;
            }
            if (rc < 0 && errno == EINTR)
            {
                continue;
            }
            break;
        }
#endif

#ifdef _WIN32
        // Race guard: CancelIoEx above cancels only I/O that is pending right now. If the worker took a snapshot of
        // mHandle but has not entered ReadFile yet when we get here, that first cancel does nothing and the next
        // ReadFile of the worker would block forever. Loop on WaitForSingleObject with a short interval and cancel
        // again on each miss until the worker exits. CancelIoEx and CancelSynchronousIo are idempotent, so repeating
        // them is safe, and the short wait keeps the loop from spinning.
        if (mWorker.joinable() && std::this_thread::get_id() != mWorker.get_id())
        {
            auto *const threadHandle = mWorker.native_handle();
            constexpr DWORD CANCEL_POLL_INTERVAL_MS = 25;
            while (true)
            {
                const DWORD waitResult = ::WaitForSingleObject(threadHandle, CANCEL_POLL_INTERVAL_MS);
                if (waitResult == WAIT_OBJECT_0 || waitResult == WAIT_FAILED)
                {
                    break;
                }
                if (IsValidNative(handleSnapshot))
                {
                    ::CancelIoEx(handleSnapshot, nullptr);
                }
                // Belt and braces: target the pending synchronous I/O of the worker thread directly. It covers any
                // ReadFile issued after the last CancelIoEx.
                ::CancelSynchronousIo(threadHandle);
            }
            mWorker.join();
        }
#else
        if (mWorker.joinable() && std::this_thread::get_id() != mWorker.get_id())
        {
            mWorker.join();
        }
#endif

        // It is safe to close now. The worker has exited, so no ReadFile or read is in flight on this handle.
        {
            const std::scoped_lock lock(mMutex);
            const NativeHandle h = mHandle;
            mHandle = INVALID_NATIVE;
            CloseNative(h);
        }
#ifndef _WIN32
        if (mWakeRead >= 0)
        {
            ::close(mWakeRead);
            mWakeRead = -1;
        }
        if (mWakeWrite >= 0)
        {
            ::close(mWakeWrite);
            mWakeWrite = -1;
        }
#endif

        // Release the peer Stop() calls that lost the compare-and-swap above and are parked on the latch. Publish after
        // the join and the handle close, so that a peer which returns sees a fully quiesced producer.
        {
            const std::scoped_lock lock(mStopFinishedLock);
            mStopFinished.store(true, std::memory_order_release);
        }
        mStopFinishedCv.notify_all();
    }

private:
    /** Runs the worker and ends it the same way whether the input ended, was stopped or failed. */
    void WorkerMain() noexcept
    {
        try
        {
            ReadUntilEnd();
        }
        catch (...)
        {
            // An exception that left the thread would end the program. The input ends instead, and the reader sees
            // the end of the stream.
            mLog.error(std::current_exception(), "the standard input worker stopped on an exception");
        }

        mLog.info(
            {field::BYTES, mReadBytes, field::CANCELLED, mStopRequested.load(std::memory_order_acquire)},
            "standard input closed"
        );
        {
            const std::scoped_lock lock(mMutex);
            mWorkerExited.store(true, std::memory_order_release);
        }
        mCv.notify_all();
    }

    /** Reads and queues the input until it ends, fails or a stop is requested. */
    void ReadUntilEnd()
    {
        std::vector<char> chunk(mReadChunkBytes);
        while (!mStopRequested.load(std::memory_order_acquire))
        {
            NativeHandle handle = INVALID_NATIVE;
            {
                const std::scoped_lock lock(mMutex);
                handle = mHandle;
            }
            if (!IsValidNative(handle))
            {
                break;
            }
            // Check again after taking the snapshot of the handle, to close the race with Stop(). If Stop set
            // mStopRequested and fired CancelIoEx before we entered ReadNative, the cancel would do nothing and the
            // blocking read would hang. Stop() also repeats the cancel from a wait loop, but bailing out here avoids
            // the pending system call entirely.
            if (mStopRequested.load(std::memory_order_acquire))
            {
                break;
            }
#ifndef _WIN32
            // Wait until the input descriptor or the self-pipe wake descriptor is readable. On a wake the worker exits
            // cleanly. The read descriptor is closed only after join(), so no concurrent close(fd) races the read(fd)
            // below.
            struct ::pollfd pfds[2];
            pfds[0].fd = handle;
            pfds[0].events = POLLIN;
            pfds[0].revents = 0;
            pfds[1].fd = mWakeRead;
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            const int prc = ::poll(pfds, 2, -1);
            if (prc < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                mLog.warn(std::error_code(errno, std::generic_category()), "waiting for standard input failed");
                break;
            }
            if ((pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0)
            {
                break;
            }
            if ((pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) == 0)
            {
                continue;
            }
#endif
            const long long got = ReadNative(handle, chunk.data(), chunk.size());
            if (got > 0)
            {
                mReadBytes += static_cast<std::size_t>(got);
                // Waits while the queue is full. False means Stop was called while waiting.
                if (!AppendFromWorker(std::string_view(chunk.data(), static_cast<std::size_t>(got))))
                {
                    break;
                }
                continue;
            }
            // got == 0 is EOF and got == -1 is a hard error. Both are terminal for stdin, and there is nothing to
            // recover.
            if (got < 0 && !mStopRequested.load(std::memory_order_acquire))
            {
                mLog.warn("reading standard input failed");
            }
            break;
        }
    }

    jspdlog::json_logger mLog;
    /** The bytes read so far. Worker thread only. */
    std::size_t mReadBytes = 0;
    /** The input handle. mMutex guards it, so Stop can take it away from the worker. */
    NativeHandle mHandle = INVALID_NATIVE;
#ifndef _WIN32
    // The POSIX self-pipe that wakes the poll of the worker without closing the input descriptor from another thread.
    // See Stop() for the full reason.
    int mWakeRead = -1;
    int mWakeWrite = -1;
#endif
    std::size_t mReadChunkBytes;
    // Signaled by the Stop() call that won the compare-and-swap, after mWorker.join() returns and, on Windows, after
    // the deferred CloseHandle. The peers that lost park on mStopFinishedCv until then and do not touch mWorker
    // themselves, because std::thread::join cannot be called from several threads.
    std::mutex mStopFinishedLock;
    std::condition_variable mStopFinishedCv;
    std::atomic<bool> mStopFinished{false};
    std::thread mWorker;
};

} // namespace internal

bool IsStdinInteractive() noexcept
{
#ifdef _WIN32
    auto *const stdinHandle = ::GetStdHandle(STD_INPUT_HANDLE);
    if (stdinHandle == INVALID_HANDLE_VALUE || stdinHandle == nullptr)
    {
        return false;
    }
    // FILE_TYPE_CHAR covers an interactive console and also the rare case of a printer or another raw character device
    // redirected onto FD 0. Neither ends by itself, so both count as interactive.
    return ::GetFileType(stdinHandle) == FILE_TYPE_CHAR;
#else
    return ::isatty(STDIN_FILENO) != 0;
#endif
}

StdinBytesProducer::StdinBytesProducer(Options options)
    : mImpl(std::make_unique<internal::StdinBytesProducerImpl>(DuplicateStdin(), std::move(options)))
{
}

StdinBytesProducer::StdinBytesProducer(FromRawTag /*tag*/, void *opaqueHandle, Options options)
{
#ifdef _WIN32
    mImpl = std::make_unique<internal::StdinBytesProducerImpl>(static_cast<HANDLE>(opaqueHandle), std::move(options));
#else
    const int fd = static_cast<int>(reinterpret_cast<std::intptr_t>(opaqueHandle));
    mImpl = std::make_unique<internal::StdinBytesProducerImpl>(fd, std::move(options));
#endif
}

StdinBytesProducer::~StdinBytesProducer() = default;

std::size_t StdinBytesProducer::Read(std::span<char> buffer)
{
    return mImpl->Read(buffer);
}

void StdinBytesProducer::WaitForBytes(std::chrono::milliseconds timeout)
{
    mImpl->WaitForBytes(timeout);
}

void StdinBytesProducer::Stop() noexcept
{
    mImpl->Stop();
}

bool StdinBytesProducer::IsClosed() const noexcept
{
    return mImpl->IsClosed();
}

std::string StdinBytesProducer::DisplayName() const
{
    return mImpl->DisplayName();
}

std::size_t StdinBytesProducer::DroppedByteCount() const noexcept
{
    return mImpl->DroppedByteCount();
}

namespace internal
{

std::unique_ptr<StdinBytesProducer> StdinBytesProducerTestAccess::Create(
    void *opaqueHandle, StdinBytesProducer::Options options
)
{
    // Go through the private FromRawTag constructor. make_unique cannot see a private constructor even from a friend,
    // so use new and adopt the raw pointer into a unique_ptr.
    return std::unique_ptr<StdinBytesProducer>(
        new StdinBytesProducer(StdinBytesProducer::FromRawTag{}, opaqueHandle, std::move(options))
    );
}

} // namespace internal

} // namespace loglib
