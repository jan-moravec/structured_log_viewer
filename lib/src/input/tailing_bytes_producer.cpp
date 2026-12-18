#include "loglib/input/tailing_bytes_producer.hpp"

#include "loglib/core/diagnostic_fields.hpp"
#include "loglib/core/error.hpp"
#include "loglib/core/internal/path_encoding.hpp"
#include "loglib/input/internal/file_identity.hpp"

#include <efsw/efsw.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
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
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace
{
/** ssize_t exists only on POSIX, so this portable signed type gives the I/O helpers below one signature everywhere. */
using SsizeType = std::int64_t;
} // namespace

namespace loglib
{

namespace
{

#ifdef _WIN32
/** INVALID_HANDLE_VALUE is a reinterpret_cast and not a constant expression in the C++23 mode of MSVC (C2131). */
const internal::NativeFileHandle INVALID_HANDLE = INVALID_HANDLE_VALUE;
#else
constexpr internal::NativeFileHandle INVALID_HANDLE = -1;
#endif

bool IsValidHandle(internal::NativeFileHandle handle) noexcept
{
#ifdef _WIN32
    return handle != INVALID_HANDLE_VALUE && handle != nullptr;
#else
    return handle >= 0;
#endif
}

void CloseNativeHandle(internal::NativeFileHandle handle) noexcept
{
    if (!IsValidHandle(handle))
    {
        return;
    }
#ifdef _WIN32
    ::CloseHandle(handle);
#else
    ::close(handle);
#endif
}

/**
 * Makes path absolute, so the file watcher is always installed on an absolute parent folder.
 *
 * This covers a bare file name, parent folder steps, and a Windows path relative to a drive such as C:foo.log, whose
 * parent path would otherwise be empty. On error the path is returned unchanged.
 */
std::filesystem::path CanonicalizeWatchedPath(std::filesystem::path path)
{
    std::error_code ec;
    std::filesystem::path canon = std::filesystem::weakly_canonical(path, ec);
    if (ec || canon.empty())
    {
        return path;
    }
    return canon;
}

/**
 * Opens path for reading, sharing it as widely as possible so the writer can still rename or delete it. Returns
 * INVALID_HANDLE on failure.
 */
internal::NativeFileHandle OpenForTail(const std::filesystem::path &path) noexcept
{
#ifdef _WIN32
    // FILE_SHARE_DELETE is essential, because without it the producer cannot rename or unlink the file.
    // FILE_FLAG_SEQUENTIAL_SCAN hints the cache manager to read ahead.
    return ::CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr
    );
#else
    return ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
#endif
}

/**
 * The current size of the open file, or nullopt if the system call fails, for example because the handle was
 * closed.
 */
std::optional<uint64_t> SizeOfOpenHandle(internal::NativeFileHandle handle) noexcept
{
    if (!IsValidHandle(handle))
    {
        return std::nullopt;
    }
#ifdef _WIN32
    LARGE_INTEGER li{};
    if (!::GetFileSizeEx(handle, &li))
    {
        return std::nullopt;
    }
    return static_cast<uint64_t>(li.QuadPart);
#else
    struct stat st{};
    if (::fstat(handle, &st) != 0)
    {
        return std::nullopt;
    }
    return static_cast<uint64_t>(st.st_size);
#endif
}

#ifdef _WIN32
/**
 * Masks that split a 64-bit file offset into the low and high halves of an OVERLAPPED structure. Windows keeps
 * those fields in a union, and this is the documented way to set them for a read at an offset.
 */
constexpr DWORD OVERLAPPED_OFFSET_LOW_MASK = 0xFFFFFFFFu;
constexpr unsigned OVERLAPPED_OFFSET_HIGH_SHIFT = 32U;

void SetOverlappedFileOffset(OVERLAPPED &ov, uint64_t offset) noexcept
{
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): Win32 API layout
    ov.Offset = static_cast<DWORD>(offset & OVERLAPPED_OFFSET_LOW_MASK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
    ov.OffsetHigh = static_cast<DWORD>(offset >> OVERLAPPED_OFFSET_HIGH_SHIFT);
}
#endif

/**
 * Reads up to size bytes at offset without moving a shared file position. A short read at the end of the file is
 * normal. Returns -1 on an error.
 */
SsizeType ReadAtOffset(internal::NativeFileHandle handle, void *out, size_t size, uint64_t offset) noexcept
{
    if (!IsValidHandle(handle) || size == 0)
    {
        return 0;
    }
#ifdef _WIN32
    OVERLAPPED ov{};
    SetOverlappedFileOffset(ov, offset);
    DWORD bytesRead = 0;
    const DWORD toRead = static_cast<DWORD>(std::min<size_t>(size, std::numeric_limits<DWORD>::max()));
    if (!::ReadFile(handle, out, toRead, &bytesRead, &ov))
    {
        const DWORD err = ::GetLastError();
        if (err == ERROR_HANDLE_EOF)
        {
            return 0;
        }
        return -1;
    }
    return static_cast<SsizeType>(bytesRead);
#else
    SsizeType total = 0;
    char *outChars = static_cast<char *>(out);
    while (std::cmp_less(total, size))
    {
        const auto pos = static_cast<off_t>(offset + static_cast<uint64_t>(total));
        const ssize_t n = ::pread(handle, outChars + total, size - static_cast<size_t>(total), pos);
        if (n == 0)
        {
            break; // EOF
        }
        if (n < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            return -1;
        }
        total += static_cast<SsizeType>(n);
    }
    return total;
#endif
}

} // namespace

namespace internal
{

class TailingBytesProducerImpl;

namespace
{

/** Receives the watcher's events for the parent folder and passes on those for the tailed file. */
class TailingBytesProducerWatcherListener final : public efsw::FileWatchListener
{
public:
    TailingBytesProducerWatcherListener(TailingBytesProducerImpl *impl, std::string filename) noexcept
        : mImpl(impl), mFilename(std::move(filename))
    {
    }

    void handleFileAction(
        efsw::WatchID /*watchid*/,
        const std::string & /*dir*/,
        const std::string &filename,
        efsw::Action /*action*/,
        const std::string &oldFilename = ""
    ) override;

private:
    TailingBytesProducerImpl *mImpl;
    std::string mFilename;
};

} // namespace

/**
 * The implementation of TailingBytesProducer. It owns the worker thread, the mutex and condition variable that
 * guard the byte queue, and the file watcher.
 */
class TailingBytesProducerImpl
{
public:
    TailingBytesProducerImpl(std::filesystem::path path, size_t retentionLines, TailingBytesProducer::Options options);

    ~TailingBytesProducerImpl();

    TailingBytesProducerImpl(const TailingBytesProducerImpl &) = delete;
    TailingBytesProducerImpl &operator=(const TailingBytesProducerImpl &) = delete;
    TailingBytesProducerImpl(TailingBytesProducerImpl &&) = delete;
    TailingBytesProducerImpl &operator=(TailingBytesProducerImpl &&) = delete;

    size_t Read(std::span<char> buffer);
    void WaitForBytes(std::chrono::milliseconds timeout);
    void Stop() noexcept;
    [[nodiscard]] bool IsClosed() const noexcept;
    [[nodiscard]] std::string DisplayName() const;
    void SetRotationCallback(const std::function<void()> &callback);
    void SetStatusCallback(const std::function<void(SourceStatus)> &callback);
    [[nodiscard]] size_t RotationCount() const noexcept;
    [[nodiscard]] size_t PollCount() const noexcept;
    [[nodiscard]] size_t DroppedByteCount() const noexcept;

    /** Wakes the worker. Called from the watcher's thread. */
    void OnWatcherEvent() noexcept;

private:
    /** Runs the worker and ends it the same way whether the tail stopped or failed. */
    void WorkerMain() noexcept;
    /** Pre-fills, then follows the file until a stop, and flushes the partial line. */
    void FollowFile();
    /**
     * Queues the last retention lines of the file before tailing starts. If they do not fit in the scan budget,
     * it queues the complete lines inside the scanned range.
     */
    void Prefill();
    /** Returns true if the file was rotated and the producer moved to the new file. Worker thread only. */
    bool DetectAndRecoverRotation();
    /** Reads up to Options::readChunkBytes and queues the complete lines. Worker thread only. */
    size_t ReadMoreBytes();
    /** Worker thread only. */
    void CloseHandle() noexcept;
    /** The caller holds mMutex. */
    void AppendBytesAndSplitLocked(const char *data, size_t size);
    /** Queues the unfinished last line, adding a newline, and clears it. The caller holds mMutex. */
    void FlushPartialLineLocked();
    /** Frees the consumed front of the queue once enough of it was read. The caller holds mMutex. */
    void CompactReadyBufferIfNeededLocked();
    /** Calls the rotation callback, at most once per Options::rotationDebounce. */
    void FireRotationCallbackIfDebounced();

    /** Calls the status callback only when the status changes. The caller must not hold mMutex. */
    void FireStatusCallbackIfChanged(SourceStatus status);

    std::filesystem::path mPath;
    std::string mFileName; // basename used for filtering watcher events
    std::string mDisplayName;
    jspdlog::json_logger mLog;
    size_t mRetentionLines;
    TailingBytesProducer::Options mOptions;

    mutable std::mutex mMutex;
    std::condition_variable mCv;

    // Protected by mMutex:
    std::vector<char> mReadyBuffer;
    size_t mReadyConsumed = 0;
    std::string mPartialLine;
    bool mWatcherEventPending = false;
    bool mSkippingOversizedLine = false;
    bool mWaiting = false; // true in branch (ii) "path missing" state

    std::atomic<bool> mStopRequested{false};
    std::atomic<bool> mWorkerExited{false};
    std::atomic<size_t> mRotationCount{0};
    std::atomic<size_t> mPollCount{0};
    std::atomic<size_t> mDroppedByteCount{0};

    // A separate mutex, so that user callbacks are never called while the busy mMutex is held.
    mutable std::mutex mCallbackMutex;
    std::function<void()> mRotationCallback;
    std::function<void(SourceStatus)> mStatusCallback;
    std::chrono::steady_clock::time_point mLastRotationFireTime;
    SourceStatus mLastReportedStatus = SourceStatus::Running;

    // Worker-thread-only state (no lock needed):
    NativeFileHandle mHandle = INVALID_HANDLE;
    FileIdentity mIdentityAtOpen;
    uint64_t mReadOffset = 0;
    bool mRotationInProgress = false;

    // The efsw integration. It is destroyed from the destructor after the worker has joined, so the listener can never
    // fire on a half-destroyed impl.
    std::unique_ptr<TailingBytesProducerWatcherListener> mWatcherListener;
    std::unique_ptr<efsw::FileWatcher> mWatcher;
    efsw::WatchID mWatchID = 0;

    std::thread mWorker;
};

namespace
{

void TailingBytesProducerWatcherListener::handleFileAction(
    efsw::WatchID /*watchid*/,
    const std::string & /*dir*/,
    const std::string &filename,
    efsw::Action /*action*/,
    const std::string &oldFilename
)
{
    if (mImpl == nullptr)
    {
        return;
    }
    if (filename == mFilename || oldFilename == mFilename)
    {
        mImpl->OnWatcherEvent();
    }
}

} // namespace

TailingBytesProducerImpl::TailingBytesProducerImpl(
    std::filesystem::path path, size_t retentionLines, TailingBytesProducer::Options options
)
    // Canonicalize up front, so that every later computation (basename, display name, watcher parent) sees an absolute
    // path.
    : mPath(CanonicalizeWatchedPath(std::move(path))),
      mFileName(PathToUtf8(mPath.filename())),
      mDisplayName(PathToUtf8(mPath)),
      mLog(options.logger.with({field::INPUT, mDisplayName})),
      mRetentionLines(std::max<size_t>(retentionLines, 1)),
      mOptions(options),
      mHandle(OpenForTail(mPath))
{
    // Open synchronously. A transient ENOENT during tailing is handled by the rotation branch (ii) of the worker, not
    // here.

    if (!IsValidHandle(mHandle))
    {
#ifdef _WIN32
        const std::error_code ec(static_cast<int>(::GetLastError()), std::system_category());
#else
        const std::error_code ec(errno, std::generic_category());
#endif
        throw IoError("TailingBytesProducer: failed to open '" + mDisplayName + "'", ec);
    }
    mIdentityAtOpen = FromOpenHandle(mHandle);

    // Pre-fill runs from the prologue of the worker and not here, so that a backwards newline scan of a multi-gigabyte
    // file never blocks the calling thread. Read returns 0 until pre-fill delivers bytes, and the parser parks on
    // WaitForBytes.

    // Watch the parent directory, because Linux inotify and macOS FSEvents work at directory granularity and the
    // listener filters by basename. The current_path fallback below covers pathological inputs where weakly_canonical
    // declined (symlink loop, out of memory, file system rejection).
    if (!mOptions.disableNativeWatcher)
    {
        try
        {
            mWatcher = std::make_unique<efsw::FileWatcher>();
            mWatcherListener = std::make_unique<TailingBytesProducerWatcherListener>(this, mFileName);

            std::filesystem::path parent = mPath.parent_path();
            if (parent.empty())
            {
                parent = std::filesystem::current_path();
            }

            mWatchID = mWatcher->addWatch(PathToUtf8(parent), mWatcherListener.get(), false);
            if (mWatchID > 0)
            {
                mWatcher->watch();
            }
            else
            {
                // efsw reports the failure as an id that is not positive. The worker polls.
                mLog.warn("file watching failed, polling instead");
            }
        }
        catch (...)
        {
            mLog.warn(std::current_exception(), "file watching failed, polling instead");
            // efsw can throw on resource exhaustion, and polling is the graceful fallback.
            mWatcher.reset();
            mWatcherListener.reset();
        }
    }

    mLog.info("tail started");
    mWorker = std::thread([this] { WorkerMain(); });
}

TailingBytesProducerImpl::~TailingBytesProducerImpl()
{
    Stop();
    if (mWorker.joinable())
    {
        mWorker.join();
    }
    // Tear the watcher down after the worker has joined, so that the listener never fires on a partially destroyed
    // impl.
    if (mWatcher && mWatchID > 0)
    {
        mWatcher->removeWatch(mWatchID);
    }
    mWatcher.reset();
    mWatcherListener.reset();
    CloseHandle();
}

size_t TailingBytesProducerImpl::Read(std::span<char> buffer)
{
    if (buffer.empty())
    {
        return 0;
    }

    const std::scoped_lock lock(mMutex);
    const size_t available = mReadyBuffer.size() - mReadyConsumed;
    if (available == 0)
    {
        return 0;
    }
    const size_t toCopy = std::min(available, buffer.size());
    std::memcpy(buffer.data(), mReadyBuffer.data() + mReadyConsumed, toCopy);
    mReadyConsumed += toCopy;
    CompactReadyBufferIfNeededLocked();
    return toCopy;
}

void TailingBytesProducerImpl::WaitForBytes(std::chrono::milliseconds timeout)
{
    std::unique_lock<std::mutex> lock(mMutex);
    const auto predicate = [&] {
        return (mReadyBuffer.size() - mReadyConsumed) > 0 || mStopRequested.load(std::memory_order_acquire) ||
               mWorkerExited.load(std::memory_order_acquire);
    };
    if (timeout.count() <= 0)
    {
        return; // non-blocking
    }
    mCv.wait_for(lock, timeout, predicate);
}

void TailingBytesProducerImpl::Stop() noexcept
{
    if (mStopRequested.exchange(true, std::memory_order_acq_rel))
    {
        return; // already stopped
    }
    {
        const std::scoped_lock lock(mMutex);
        mWatcherEventPending = true;
    }
    mCv.notify_all();
}

bool TailingBytesProducerImpl::IsClosed() const noexcept
{
    if (!mWorkerExited.load(std::memory_order_acquire))
    {
        return false;
    }
    const std::scoped_lock lock(mMutex);
    return (mReadyBuffer.size() - mReadyConsumed) == 0;
}

std::string TailingBytesProducerImpl::DisplayName() const
{
    return mDisplayName;
}

void TailingBytesProducerImpl::SetRotationCallback(const std::function<void()> &callback)
{
    const std::scoped_lock lock(mCallbackMutex);
    mRotationCallback = callback;
}

void TailingBytesProducerImpl::SetStatusCallback(const std::function<void(SourceStatus)> &callback)
{
    // Like TcpServerProducer and UdpServerProducer, take a snapshot of the last reported status under the lock and
    // replay it once outside the lock. A consumer that subscribes after a Waiting transition, for example because the
    // file went missing before the callback was wired, then sees the live state and not an inconsistent implicit
    // Running baseline. Edge-triggered firing inside FireStatusCallbackIfChanged is unaffected, because
    // mLastReportedStatus is not touched here.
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

size_t TailingBytesProducerImpl::RotationCount() const noexcept
{
    return mRotationCount.load(std::memory_order_acquire);
}

size_t TailingBytesProducerImpl::PollCount() const noexcept
{
    return mPollCount.load(std::memory_order_acquire);
}

size_t TailingBytesProducerImpl::DroppedByteCount() const noexcept
{
    return mDroppedByteCount.load(std::memory_order_acquire);
}

void TailingBytesProducerImpl::OnWatcherEvent() noexcept
{
    {
        const std::scoped_lock lock(mMutex);
        mWatcherEventPending = true;
    }
    mCv.notify_all();
}

void TailingBytesProducerImpl::WorkerMain() noexcept
{
    try
    {
        FollowFile();
    }
    catch (...)
    {
        // An exception that left the thread would end the program. The tail ends instead, and the reader sees the end
        // of the stream.
        mLog.error(std::current_exception(), "the tail worker stopped on an exception");
    }

    CloseHandle();
    mLog.info({field::DROPPED_BYTES, mDroppedByteCount.load(std::memory_order_acquire)}, "tail stopped");
    mWorkerExited.store(true, std::memory_order_release);
    mCv.notify_all();
}

void TailingBytesProducerImpl::FollowFile()
{
    // Pre-fill runs from the prologue of the worker and not from the constructor, so that a backwards newline scan of a
    // multi-gigabyte file never blocks the caller.
    if (!mStopRequested.load(std::memory_order_acquire))
    {
        Prefill();
    }

    while (!mStopRequested.load(std::memory_order_acquire))
    {
        bool didWork = false;

        if (DetectAndRecoverRotation())
        {
            didWork = true;
        }

        bool queueHasRoom = false;
        {
            const std::scoped_lock lock(mMutex);
            queueHasRoom = mReadyBuffer.size() - mReadyConsumed < mOptions.maxQueueBytes;
        }
        if (IsValidHandle(mHandle) && queueHasRoom)
        {
            const size_t n = ReadMoreBytes();
            if (n > 0)
            {
                didWork = true;
            }
        }

        if (mStopRequested.load(std::memory_order_acquire))
        {
            break;
        }

        mPollCount.fetch_add(1, std::memory_order_acq_rel);

        if (!didWork)
        {
            // Park until a watcher event fires, Stop is requested or the poll interval elapses.
            std::unique_lock<std::mutex> lock(mMutex);
            mCv.wait_for(lock, mOptions.pollInterval, [&] {
                return mWatcherEventPending || mStopRequested.load(std::memory_order_acquire);
            });
            mWatcherEventPending = false;
        }
        else
        {
            const std::scoped_lock lock(mMutex);
            mWatcherEventPending = false;
        }
    }

    // Flush the partial-line buffer as a synthetic final line, unless a rotation is in progress.
    {
        const std::scoped_lock lock(mMutex);
        if (!mRotationInProgress)
        {
            FlushPartialLineLocked();
        }
        else
        {
            mPartialLine.clear();
        }
    }
}

void TailingBytesProducerImpl::Prefill()
{
    const auto sizeOpt = SizeOfOpenHandle(mHandle);
    if (!sizeOpt.has_value() || *sizeOpt == 0)
    {
        mReadOffset = 0;
        return;
    }
    const uint64_t fileSize = *sizeOpt;

    // Walk backwards in chunks of Options::prefillChunkBytes, counting newlines up to N+1. The byte after the (N+1)-th
    // newline from the end starts the last N complete lines.
    const size_t targetNewlines = mRetentionLines + 1;
    uint64_t pos = fileSize;
    size_t newlinesSeen = 0;
    uint64_t lineStart = 0; // default: keep the whole file
    bool boundaryFound = false;
    std::vector<char> chunk;
    chunk.resize(mOptions.prefillChunkBytes);

    // Bound the scan, so a file without newlines or with huge lines cannot hold up the worker. When the budget runs out
    // first, the complete lines inside the scanned range are kept.
    uint64_t scannedBytes = 0;
    // The start of the earliest complete line seen so far. Pre-fill starts there if the budget runs out before N lines
    // are found.
    std::optional<uint64_t> earliestLineStart;

    while (pos > 0 && !boundaryFound)
    {
        const uint64_t chunkSize = std::min<uint64_t>(pos, mOptions.prefillChunkBytes);
        pos -= chunkSize;
        const SsizeType n = ReadAtOffset(mHandle, chunk.data(), static_cast<size_t>(chunkSize), pos);
        if (n <= 0)
        {
            // Read failed; abandon prefill and tail from file_size.
            mReadOffset = fileSize;
            return;
        }
        scannedBytes += static_cast<uint64_t>(n);
        for (auto i = static_cast<size_t>(n); i > 0; --i)
        {
            const size_t idx = i - 1U;
            if (chunk.at(idx) == '\n')
            {
                earliestLineStart = pos + i; // first byte AFTER this newline
                ++newlinesSeen;
                if (newlinesSeen == targetNewlines)
                {
                    lineStart = pos + i; // first byte AFTER the newline
                    boundaryFound = true;
                    break;
                }
            }
        }
        if (!boundaryFound && mOptions.prefillMaxScanBytes != 0 && scannedBytes >= mOptions.prefillMaxScanBytes)
        {
            // Scan budget exhausted. Keep the complete lines that were scanned, even if they are fewer than the
            // retention. With no line boundary in the range there is nothing to keep, so tailing starts at EOF.
            if (!earliestLineStart.has_value())
            {
                mReadOffset = fileSize;
                return;
            }
            lineStart = *earliestLineStart;
            break;
        }
    }

    if (lineStart < fileSize)
    {
        const uint64_t toRead = fileSize - lineStart;
        std::vector<char> body(static_cast<size_t>(toRead));
        const SsizeType n = ReadAtOffset(mHandle, body.data(), body.size(), lineStart);
        if (n > 0)
        {
            const std::scoped_lock lock(mMutex);
            AppendBytesAndSplitLocked(body.data(), static_cast<size_t>(n));
        }
    }

    // Tailing resumes from the EOF seen at pre-fill time. A partial last line was kept by AppendBytesAndSplitLocked and
    // seeds the partial-line state of the tail.
    mReadOffset = fileSize;

    // Wake any consumer parked on WaitForBytes, so that it does not sleep until pollInterval after the pre-fill data
    // lands.
    mCv.notify_all();
}

bool TailingBytesProducerImpl::DetectAndRecoverRotation()
{
    const FileIdentity pathId = FromPath(mPath);
    const FileIdentity handleId = FromOpenHandle(mHandle);

    // Branch (i): the identity changed, because a rename and create or a delete and recreate finished between two
    // polls.
    if (pathId.valid && handleId.valid && pathId != handleId)
    {
        mRotationInProgress = true;

        // The retired file may still hold bytes written before the rename.
        while (!mStopRequested.load(std::memory_order_acquire))
        {
            {
                std::unique_lock<std::mutex> lock(mMutex);
                if (mReadyBuffer.size() - mReadyConsumed >= mOptions.maxQueueBytes)
                {
                    mCv.wait_for(lock, mOptions.pollInterval, [&] {
                        return mStopRequested.load(std::memory_order_acquire);
                    });
                    continue;
                }
            }
            if (ReadMoreBytes() == 0)
            {
                break;
            }
        }
        CloseHandle();
        mHandle = OpenForTail(mPath);
        mIdentityAtOpen = FromOpenHandle(mHandle);
        mReadOffset = 0;
        const bool wasWaiting = mWaiting;
        // A failed open is retried from the waiting state.
        mWaiting = !IsValidHandle(mHandle);

        {
            const std::scoped_lock lock(mMutex);
            FlushPartialLineLocked();
        }
        mCv.notify_all();

        mLog.debug("file rotated");
        mRotationCount.fetch_add(1, std::memory_order_acq_rel);
        FireRotationCallbackIfDebounced();
        if (wasWaiting != mWaiting)
        {
            if (mWaiting)
            {
                mLog.info("file missing, waiting for it");
            }
            FireStatusCallbackIfChanged(mWaiting ? SourceStatus::Waiting : SourceStatus::Running);
        }
        mRotationInProgress = false;
        return true;
    }

    // Branch (ii): the path is missing. Keep the old handle open. Later polls either see the path reappear (branch i)
    // or find it still missing.
    if (!pathId.valid)
    {
        if (!mWaiting)
        {
            mWaiting = true;
            // An open handle still reads the rest of a partial line.
            if (!IsValidHandle(mHandle))
            {
                const std::scoped_lock lock(mMutex);
                mPartialLine.clear();
            }
            mLog.info("file missing, waiting for it");
            FireStatusCallbackIfChanged(SourceStatus::Waiting);
        }
        return false;
    }

    // The path is present and the identity matches. If the producer was waiting and the handle is invalid, open it
    // again.
    if (mWaiting && !IsValidHandle(mHandle))
    {
        mHandle = OpenForTail(mPath);
        if (!IsValidHandle(mHandle))
        {
            return false;
        }
        mRotationInProgress = true;

        mIdentityAtOpen = FromOpenHandle(mHandle);
        mReadOffset = 0;
        mWaiting = false;

        {
            const std::scoped_lock lock(mMutex);
            mPartialLine.clear();
        }

        mLog.info("file reopened");
        mRotationCount.fetch_add(1, std::memory_order_acq_rel);
        FireRotationCallbackIfDebounced();
        FireStatusCallbackIfChanged(SourceStatus::Running);
        mRotationInProgress = false;
        return true;
    }
    if (mWaiting)
    {
        // The path reappeared while our handle stayed open. That is rare on POSIX and possible on Windows with
        // FILE_SHARE_DELETE.
        mWaiting = false;
        mLog.info("file reappeared");
        FireStatusCallbackIfChanged(SourceStatus::Running);
    }

    // Branch (iii): copytruncate or an in-place truncate. Use the size of the open handle and not of the path, so that
    // a rotation with a colliding identity cannot mask this branch.
    const auto handleSizeOpt = SizeOfOpenHandle(mHandle);
    if (handleSizeOpt.has_value() && *handleSizeOpt < mReadOffset)
    {
        mRotationInProgress = true;

        // Seek to 0 on the existing handle and do not open the file again, because the producer may rely on our share
        // mode.
        mReadOffset = 0;

        {
            const std::scoped_lock lock(mMutex);
            mPartialLine.clear();
        }

        mLog.debug("file truncated");
        mRotationCount.fetch_add(1, std::memory_order_acq_rel);
        FireRotationCallbackIfDebounced();
        mRotationInProgress = false;
        return true;
    }

    return false;
}

size_t TailingBytesProducerImpl::ReadMoreBytes()
{
    const auto sizeOpt = SizeOfOpenHandle(mHandle);
    if (!sizeOpt.has_value())
    {
        return 0;
    }
    const uint64_t size = *sizeOpt;
    if (size <= mReadOffset)
    {
        return 0;
    }
    const uint64_t available = size - mReadOffset;
    const auto toRead = static_cast<size_t>(std::min<uint64_t>(available, mOptions.readChunkBytes));

    std::vector<char> scratch(toRead);
    const SsizeType n = ReadAtOffset(mHandle, scratch.data(), toRead, mReadOffset);
    if (n <= 0)
    {
        return 0;
    }
    mReadOffset += static_cast<uint64_t>(n);

    {
        const std::scoped_lock lock(mMutex);
        AppendBytesAndSplitLocked(scratch.data(), static_cast<size_t>(n));
    }
    mCv.notify_all();
    return static_cast<size_t>(n);
}

void TailingBytesProducerImpl::CloseHandle() noexcept
{
    if (IsValidHandle(mHandle))
    {
        CloseNativeHandle(mHandle);
    }
    mHandle = INVALID_HANDLE;
}

void TailingBytesProducerImpl::AppendBytesAndSplitLocked(const char *data, size_t size)
{
    std::string_view incoming(data, size);
    if (mSkippingOversizedLine)
    {
        const size_t newline = incoming.find('\n');
        const size_t skipped = newline == std::string_view::npos ? incoming.size() : newline + 1;
        mDroppedByteCount.fetch_add(skipped, std::memory_order_acq_rel);
        incoming.remove_prefix(skipped);
        mSkippingOversizedLine = newline == std::string_view::npos;
    }
    if (incoming.empty())
    {
        return;
    }
    // Only the new bytes can hold a newline, because earlier ones were split off.
    const size_t lastNewline = incoming.rfind('\n');
    const size_t priorPartial = mPartialLine.size();
    mPartialLine.append(incoming);
    if (lastNewline != std::string_view::npos)
    {
        const size_t completeBytes = priorPartial + lastNewline + 1;
        const auto completeEnd =
            std::next(mPartialLine.begin(), static_cast<std::string::difference_type>(completeBytes));
        mReadyBuffer.insert(mReadyBuffer.end(), mPartialLine.begin(), completeEnd);
        mPartialLine.erase(0, completeBytes);
    }
    if (mPartialLine.size() > mOptions.maxLineBytes)
    {
        mDroppedByteCount.fetch_add(mPartialLine.size(), std::memory_order_acq_rel);
        mPartialLine.clear();
        mSkippingOversizedLine = true;
    }
}

void TailingBytesProducerImpl::FlushPartialLineLocked()
{
    if (mPartialLine.empty())
    {
        return;
    }
    mReadyBuffer.insert(mReadyBuffer.end(), mPartialLine.begin(), mPartialLine.end());
    if (mReadyBuffer.empty() || mReadyBuffer.back() != '\n')
    {
        mReadyBuffer.push_back('\n');
    }
    mPartialLine.clear();
}

void TailingBytesProducerImpl::CompactReadyBufferIfNeededLocked()
{
    // Compact once half the buffer, or 64 KiB if that is larger, has been consumed. That is amortized O(1) per byte.
    constexpr size_t MIN_COMPACT_BYTES = 64 * 1024;
    if (mReadyConsumed >= MIN_COMPACT_BYTES && mReadyConsumed * 2 >= mReadyBuffer.size())
    {
        const auto eraseEnd =
            std::next(mReadyBuffer.begin(), static_cast<std::vector<char>::difference_type>(mReadyConsumed));
        mReadyBuffer.erase(mReadyBuffer.begin(), eraseEnd);
        mReadyConsumed = 0;
    }
}

void TailingBytesProducerImpl::FireRotationCallbackIfDebounced()
{
    const auto now = std::chrono::steady_clock::now();
    std::function<void()> cb;
    {
        const std::scoped_lock lock(mCallbackMutex);
        if (now - mLastRotationFireTime < mOptions.rotationDebounce)
        {
            return; // collapse rapid back-to-back rotations
        }
        mLastRotationFireTime = now;
        cb = mRotationCallback;
    }
    if (cb)
    {
        cb();
    }
}

void TailingBytesProducerImpl::FireStatusCallbackIfChanged(SourceStatus status)
{
    std::function<void(SourceStatus)> cb;
    {
        const std::scoped_lock lock(mCallbackMutex);
        if (status == mLastReportedStatus)
        {
            return; // edge-triggered: only fire on transitions
        }
        mLastReportedStatus = status;
        cb = mStatusCallback;
    }
    if (cb)
    {
        cb(status);
    }
}

} // namespace internal

TailingBytesProducer::TailingBytesProducer(std::filesystem::path path, size_t retentionLines)
    : TailingBytesProducer(std::move(path), retentionLines, Options{})
{
}

TailingBytesProducer::TailingBytesProducer(std::filesystem::path path, size_t retentionLines, Options options)
    : mImpl(std::make_unique<internal::TailingBytesProducerImpl>(std::move(path), retentionLines, options))
{
}

TailingBytesProducer::~TailingBytesProducer() = default;

size_t TailingBytesProducer::Read(std::span<char> buffer)
{
    return mImpl->Read(buffer);
}

void TailingBytesProducer::WaitForBytes(std::chrono::milliseconds timeout)
{
    mImpl->WaitForBytes(timeout);
}

void TailingBytesProducer::Stop() noexcept
{
    mImpl->Stop();
}

bool TailingBytesProducer::IsClosed() const noexcept
{
    return mImpl->IsClosed();
}

std::string TailingBytesProducer::DisplayName() const
{
    return mImpl->DisplayName();
}

void TailingBytesProducer::SetRotationCallback(const std::function<void()> &callback)
{
    mImpl->SetRotationCallback(callback);
}

void TailingBytesProducer::SetStatusCallback(const std::function<void(SourceStatus)> &callback)
{
    mImpl->SetStatusCallback(callback);
}

size_t TailingBytesProducer::RotationCount() const noexcept
{
    return mImpl->RotationCount();
}

size_t TailingBytesProducer::PollCount() const noexcept
{
    return mImpl->PollCount();
}

size_t TailingBytesProducer::DroppedByteCount() const noexcept
{
    return mImpl->DroppedByteCount();
}

} // namespace loglib
