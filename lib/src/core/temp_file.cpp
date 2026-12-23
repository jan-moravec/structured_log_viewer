#include "loglib/core/internal/temp_file.hpp"

#include "loglib/core/error.hpp"
#include "loglib/core/internal/path_encoding.hpp"

#include <fmt/format.h>

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace loglib::internal
{

namespace
{

constexpr int MAX_CREATE_ATTEMPTS = 8;

/** The amount of new bytes after which the system is asked to start writing them to the disk. */
constexpr std::uint64_t WRITE_EARLY_BYTES = std::uint64_t{8} * 1024 * 1024;

/** The scratch files of decompression start with this, so that a leftover is easy to recognize. */
constexpr const char *SCRATCH_PREFIX = "slv-decompressed-";

[[nodiscard]] std::error_code LastErrno() noexcept
{
    return {errno, std::generic_category()};
}

/** The error of the last sync. FlushFileBuffers sets the Windows error and not errno. */
[[nodiscard]] std::error_code LastSyncError() noexcept
{
#ifdef _WIN32
    return {static_cast<int>(::GetLastError()), std::system_category()};
#else
    return LastErrno();
#endif
}

/** Deletes a file without throwing and without touching errno or the saved error. */
void RemoveQuietly(const std::filesystem::path &path) noexcept
{
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

/** Builds prefix, 40 hex digits and ".tmp" in directory. */
[[nodiscard]] std::filesystem::path MakeUniquePath(
    const std::filesystem::path &directory, const std::filesystem::path &prefix
)
{
    // Mix random_device with steady_clock, because random_device alone is deterministic on some platforms.
    static std::atomic<std::uint32_t> counter{0};
    std::random_device rd;
    const std::uint64_t r1 = (static_cast<std::uint64_t>(rd()) << 32U) | rd();
    const std::uint64_t r2 = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::uint32_t c = counter.fetch_add(1, std::memory_order_relaxed);

    std::filesystem::path name = prefix;
    name += fmt::format("{:016x}{:016x}{:08x}.tmp", r1, r2, c);
    return directory / name;
}

struct OpenResult
{
    std::FILE *file = nullptr;
    bool collided = false;
    int savedErrno = 0;
};

/** Creates path as a new file and opens it for binary writing. An existing file is never opened. */
[[nodiscard]] OpenResult TryOpenExclusive(const std::filesystem::path &path, [[maybe_unused]] bool ownerOnly) noexcept
{
#ifdef _WIN32
    std::FILE *raw = nullptr;
    const errno_t err = ::_wfopen_s(&raw, path.native().c_str(), L"wbxN");
    if (err != 0 || raw == nullptr)
    {
        return {.file = nullptr, .collided = err == EEXIST, .savedErrno = err != 0 ? err : EIO};
    }
    return {.file = raw, .collided = false, .savedErrno = 0};
#else
    // The POSIX open flags are int by definition. NOLINTBEGIN(bugprone-signed-bitwise)
    const int flags = O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC;
    // NOLINTEND(bugprone-signed-bitwise)
    // A sibling replaces the destination, so it gets the mode of any new file, 0666 trimmed by the umask. A scratch
    // file is for its owner only.
    const auto mode = static_cast<mode_t>(ownerOnly ? (S_IRUSR | S_IWUSR) : 0666);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,hicpp-vararg)
    const int fd = ::open(path.c_str(), flags, mode);
    if (fd < 0)
    {
        const int savedErrno = errno;
        return {.file = nullptr, .collided = savedErrno == EEXIST, .savedErrno = savedErrno};
    }
    std::FILE *raw = ::fdopen(fd, "wb");
    if (raw == nullptr)
    {
        const int savedErrno = errno;
        ::close(fd);
        RemoveQuietly(path);
        return {.file = nullptr, .collided = false, .savedErrno = savedErrno};
    }
    return {.file = raw, .collided = false, .savedErrno = 0};
#endif
}

/** Flushes the kernel buffers of an open file to the disk. */
[[nodiscard]] bool SyncToDisk(std::FILE *file) noexcept
{
#ifdef _WIN32
    const int fd = ::_fileno(file);
    if (fd == -1)
    {
        return false;
    }
    // NOLINTNEXTLINE(performance-no-int-to-ptr) -- CRT idiom; _get_osfhandle returns intptr_t by design.
    auto *const handle = reinterpret_cast<HANDLE>(::_get_osfhandle(fd));
    if (handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    return ::FlushFileBuffers(handle) != 0;
#else
    const int fd = ::fileno(file);
    if (fd == -1)
    {
        return false;
    }
    return ::fsync(fd) == 0;
#endif
}

/**
 * Asks the system to start writing a part of an open file to the disk, without waiting for it. It only saves time in a
 * later SyncToDisk, so a failure does not matter. Does nothing where the system has no such call.
 */
void StartWritingToDisk(
    [[maybe_unused]] std::FILE *file, [[maybe_unused]] std::uint64_t offset, [[maybe_unused]] std::uint64_t size
) noexcept
{
#ifdef __linux__
    if (const int fd = ::fileno(file); fd != -1)
    {
        (void)::sync_file_range(fd, static_cast<off_t>(offset), static_cast<off_t>(size), SYNC_FILE_RANGE_WRITE);
    }
#endif
}

/** Says why replacing destination failed, naming the usual Windows causes. */
[[nodiscard]] std::string ReplaceFailureMessage(
    const std::filesystem::path &destination, [[maybe_unused]] const std::error_code &error
)
{
    const std::string destUtf8 = PathToUtf8(destination);
#ifdef _WIN32
    constexpr int ERROR_ACCESS_DENIED_CODE = 5;
    constexpr int ERROR_SHARING_VIOLATION_CODE = 32;
    if (error.category() == std::system_category())
    {
        if (error.value() == ERROR_SHARING_VIOLATION_CODE)
        {
            return fmt::format(
                "Cannot replace '{}' because another program has it open (Windows error 32, "
                "ERROR_SHARING_VIOLATION). Close the file in the other program (log viewer, editor, antivirus scan, "
                "sync client) and try again",
                destUtf8
            );
        }
        if (error.value() == ERROR_ACCESS_DENIED_CODE)
        {
            return fmt::format(
                "Cannot replace '{}' due to a permissions error (Windows error 5, ERROR_ACCESS_DENIED). Check that you "
                "can write to the destination folder and that the target file is not read-only",
                destUtf8
            );
        }
    }
#endif
    return "Failed to replace '" + destUtf8 + "'";
}

} // namespace

TempFile::TempFile()
    : TempFile(
          [] {
              std::error_code ec;
              std::filesystem::path base = std::filesystem::temp_directory_path(ec);
              if (ec)
              {
                  throw IoError("temp_directory_path() failed", ec);
              }
              return base;
          }(),
          SCRATCH_PREFIX,
          true
      )
{
}

TempFile::TempFile(const std::filesystem::path &destination)
    : TempFile(destination.parent_path(), destination.filename() += ".", false)
{
    mWriteEarly = true;
}

TempFile::TempFile(const std::filesystem::path &directory, const std::filesystem::path &prefix, bool ownerOnly)
{
    int lastErrno = 0;
    std::filesystem::path lastPath;
    for (int attempt = 0; attempt < MAX_CREATE_ATTEMPTS; ++attempt)
    {
        std::filesystem::path candidate = MakeUniquePath(directory, prefix);
        const OpenResult result = TryOpenExclusive(candidate, ownerOnly);
        if (result.file != nullptr)
        {
            mPath = std::move(candidate);
            mFile = result.file;
            return;
        }
        lastErrno = result.savedErrno;
        lastPath = std::move(candidate);
        if (!result.collided)
        {
            break;
        }
    }
    throw IoError(
        fmt::format("Failed to create temp file '{}'", PathToUtf8(lastPath)),
        std::error_code(lastErrno, std::generic_category())
    );
}

TempFile::~TempFile()
{
    if (mFile != nullptr)
    {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory,cert-err33-c)
        (void)std::fclose(mFile);
    }
    // Best-effort: a leaked temp is a footprint issue, not a correctness one.
    if (!mReplaced)
    {
        RemoveQuietly(mPath);
    }
}

void TempFile::Write(std::string_view bytes)
{
    assert(mFile != nullptr && "TempFile::Write needs a file that is still open");
    if (bytes.empty())
    {
        return;
    }
    const std::size_t wrote = std::fwrite(bytes.data(), 1, bytes.size(), mFile);
    if (wrote != bytes.size())
    {
        const std::error_code code = LastErrno();
        throw IoError(
            fmt::format("Short write to temp file '{}' ({} of {} bytes)", PathToUtf8(mPath), wrote, bytes.size()), code
        );
    }
    mWritten += bytes.size();
    if (mWriteEarly && mWritten - mStarted >= WRITE_EARLY_BYTES)
    {
        // The last bytes may still be in the buffer of the C library. No part covers those, so they go to the disk with
        // the sync at the end.
        StartWritingToDisk(mFile, mStarted, mWritten - mStarted);
        mStarted = mWritten;
    }
}

void TempFile::Close()
{
    assert(mFile != nullptr && "TempFile::Close needs a file that is still open");
    std::error_code failure;
    if (std::fflush(mFile) != 0)
    {
        failure = LastErrno();
    }
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory)
    if (std::fclose(mFile) != 0 && !failure)
    {
        failure = LastErrno();
    }
    mFile = nullptr;
    if (failure)
    {
        throw IoError(fmt::format("Failed to flush temp file '{}'", PathToUtf8(mPath)), failure);
    }
}

void TempFile::ReplaceDestination(const std::filesystem::path &destination, std::chrono::milliseconds busyTimeout)
{
    assert(mFile != nullptr && "TempFile::ReplaceDestination needs a file that is still open");
    // Network shares and file systems with deferred writes report errors only at flush, sync or close, so check all
    // three. The close always runs, so the handle is released even when the flush fails. The error of the first step
    // that failed is kept before the next step or the cleanup can change errno.
    std::error_code failure;
    if (std::fflush(mFile) != 0)
    {
        failure = LastErrno();
    }
    else if (!SyncToDisk(mFile))
    {
        failure = LastSyncError();
    }
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory)
    if (std::fclose(mFile) != 0 && !failure)
    {
        failure = LastErrno();
    }
    mFile = nullptr;
    if (failure)
    {
        RemoveQuietly(mPath);
        throw IoError("Failed to write '" + PathToUtf8(mPath) + "' to disk", failure);
    }
    const std::error_code error = RenameRetryingWhileFileBusy(mPath, destination, busyTimeout);
    if (error)
    {
        RemoveQuietly(mPath);
        throw IoError(ReplaceFailureMessage(destination, error), error);
    }
    mReplaced = true;
}

} // namespace loglib::internal
