#include "loglib/ingest/stdin_bytes_producer.hpp"
#include "loglib/ingest/internal/stdin_bytes_producer_test_access.hpp"

#include "loglib/core/error.hpp"
#include "loglib/ingest/internal/queued_producer_state.hpp"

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
        // Stop() closed the dup: read returns -1 with EBADF.
        // Treat as EOF for consumers.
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
    // fcntl is a POSIX variadic API; the cppcoreguidelines
    // vararg check has no non-vararg alternative here. NOLINTs are
    // per-call to keep the intent obvious at each site.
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
 * @brief The worker and platform handling of StdinBytesProducer. The queue, the reader-side calls and the closed state
 * come from QueuedProducerState, which waits for the reader when the queue is full, so a pipe never loses a byte.
 */
class StdinBytesProducerImpl : public QueuedProducerState
{
public:
    StdinBytesProducerImpl(NativeHandle handle, StdinBytesProducer::Options options)
        : QueuedProducerState(QueueFullPolicy::WaitForReader, options.maxQueueBytes),
          mHandle(handle),
          mReadChunkBytes(options.readChunkBytes)
    {
        mDisplayName = std::move(options.displayName);
        if (!IsValidNative(mHandle))
        {
            throw IoError("StdinBytesProducer: invalid native handle");
        }
#ifndef _WIN32
        // Self-pipe wake FDs are set up before the worker starts.
        // Stop() writes a byte to mWakeWrite to unblock the
        // worker's poll; the input FD is only closed once the
        // worker has fully exited, side-stepping the POSIX data
        // race between a concurrent close(fd) and read(fd)
        // that TSan (correctly) flags on the FD table.
        int wakeFds[2] = {-1, -1};
        MakeSelfPipe(wakeFds);
        mWakeRead = wakeFds[0];
        mWakeWrite = wakeFds[1];
#endif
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
            // Another thread already won the CAS and is (or has been)
            // driving the cancel/join sequence. std::thread::join
            // itself is not safe from multiple threads -- a second
            // join() on the same underlying handle is UB -- so we
            // must NOT touch mWorker here. Instead park on the
            // mStopFinished latch: the winner sets it under
            // mStopFinishedLock after mWorker.join() returns.
            //
            // Re-entrant call from the worker thread itself (Stop()
            // invoked from within WorkerMain, e.g. via a chained
            // owner destructor) never reaches the latch: it would
            // self-deadlock. Return immediately in that case; the
            // winner will observe mStopFinished once the worker
            // function actually returns.
            if (std::this_thread::get_id() == mWorker.get_id())
            {
                return;
            }
            std::unique_lock<std::mutex> lock(mStopFinishedLock);
            mStopFinishedCv.wait(lock, [this] { return mStopFinished.load(std::memory_order_acquire); });
            return;
        }

        // Unblock the worker so it can observe mStopRequested
        // and return. A worker that waits for room in the queue
        // is woken by WakeWaiters below; one blocked in a read is
        // woken as follows.
        //
        // Windows: CloseHandle while another thread is inside
        // ReadFile on that handle is undefined behavior (the
        // reader may hang forever); use CancelIoEx to abort
        // the pending IO, join the worker, then close.
        //
        // POSIX: close(fd) while another thread is inside
        // read(fd) is a documented data race on the FD table
        // (TSan flags it, and the kernel is only guaranteed to
        // unblock the read on modern Linux -- not on macOS, BSD,
        // or older kernels). Wake the worker through a self-pipe
        // instead: it polls [mHandle, mWakeRead] between reads,
        // observes the wake byte, drops out of the loop, and
        // returns cleanly; close(mHandle) runs only after the
        // worker has joined.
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
        // Post a wake byte through the self-pipe. Retry on
        // EINTR; EAGAIN means the wake byte is already
        // buffered and the worker will observe it on its next
        // poll. Any other error means the pipe is unusable;
        // fall through -- mStopRequested is already set, so
        // the worker will still exit on its next iteration once
        // the current read unblocks.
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
        // Race guard: CancelIoEx above only cancels
        // *currently pending* IO. If the worker snapshotted
        // mHandle but has not yet entered ReadFile by the
        // time we reached this point, that first cancel is a
        // no-op and the worker's next ReadFile would block
        // indefinitely. Loop WaitForSingleObject with a short
        // interval and re-cancel on each miss until the worker
        // exits. Both CancelIoEx and CancelSynchronousIo
        // are idempotent, so re-issuing is safe. Sleep(0) /
        // short waits keep the busy loop off a spin.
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
                // Belt-and-braces: target the worker thread's
                // pending synchronous IO directly. Covers any
                // fresh ReadFile issued after the last
                // CancelIoEx.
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

        // Safe to close now: the worker has exited so no in-flight
        // ReadFile / read remains on this handle.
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

        // Release any peer Stop() calls that CAS-lost above and are
        // parked on the latch. Publish *after* the join + handle close
        // so a peer's post-return observation sees a fully quiesced
        // producer.
        {
            const std::scoped_lock lock(mStopFinishedLock);
            mStopFinished.store(true, std::memory_order_release);
        }
        mStopFinishedCv.notify_all();
    }

private:
    void WorkerMain()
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
            // Double-check after snapshotting the handle to close
            // the race with Stop(): if Stop set mStopRequested
            // + fired CancelIoEx before we entered ReadNative,
            // the cancel would be a no-op and the blocking read
            // would hang. Stop() also retries the cancel from a
            // wait-loop, but bailing out here avoids the pending
            // syscall entirely.
            if (mStopRequested.load(std::memory_order_acquire))
            {
                break;
            }
#ifndef _WIN32
            // Wait for the input FD or the self-pipe wake FD to
            // become readable. On wake we exit cleanly; the read
            // FD is only ever closed after join(), so no
            // concurrent close(fd) races the read(fd) below.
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
                // Waits while the queue is full. False means Stop was called while waiting.
                if (!AppendFromWorker(std::string_view(chunk.data(), static_cast<std::size_t>(got))))
                {
                    break;
                }
                continue;
            }
            // got == 0 (EOF) or got == -1 (hard error). Both are
            // terminal for stdin; nothing to recover.
            break;
        }

        {
            const std::scoped_lock lock(mMutex);
            mWorkerExited.store(true, std::memory_order_release);
        }
        mCv.notify_all();
    }

    /** @brief The input handle. mMutex guards it, so Stop can take it away from the worker. */
    NativeHandle mHandle = INVALID_NATIVE;
#ifndef _WIN32
    // POSIX self-pipe used to wake the worker's poll without
    // closing the input FD from a concurrent thread. See Stop()
    // for the full rationale.
    int mWakeRead = -1;
    int mWakeWrite = -1;
#endif
    std::size_t mReadChunkBytes;
    // Signalled by the CAS-winning Stop() call after mWorker.join()
    // returns (and, on Windows, after the deferred CloseHandle).
    // CAS-losing peers park on mStopFinishedCv until then instead of
    // touching mWorker themselves -- std::thread::join is not
    // callable from multiple threads.
    std::mutex mStopFinishedLock;
    std::condition_variable mStopFinishedCv;
    std::atomic<bool> mStopFinished{false};
    std::thread mWorker;
};

} // namespace internal

StdinBytesProducer::StdinBytesProducer()
    : StdinBytesProducer(Options{})
{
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
    // Route through the private FromRawTag ctor. make_unique
    // cannot see the private ctor even from a friend, so we go
    // via new and adopt the raw pointer into unique_ptr.
    return std::unique_ptr<StdinBytesProducer>(
        new StdinBytesProducer(StdinBytesProducer::FromRawTag{}, opaqueHandle, std::move(options))
    );
}

} // namespace internal

} // namespace loglib
