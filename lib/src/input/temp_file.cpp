#include "loglib/input/internal/temp_file.hpp"

#include "loglib/core/error.hpp"
#include "loglib/core/internal/path_encoding.hpp"

#include <fmt/format.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <random>
#include <system_error>
#include <utility>

// POSIX-only headers for exclusive-create; MSVC lacks these.
#ifndef _WIN32
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace loglib::internal
{

namespace
{

// Build a unique candidate path in the system temp directory.
[[nodiscard]] std::filesystem::path MakeTempPath()
{
    std::error_code ec;
    const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
    if (ec)
    {
        throw IoError("temp_directory_path() failed", ec);
    }

    // Mix random_device with steady_clock -- random_device alone
    // is deterministic on some platforms.
    static std::atomic<std::uint32_t> counter{0};
    std::random_device rd;
    const std::uint64_t r1 = (static_cast<std::uint64_t>(rd()) << 32U) | rd();
    const std::uint64_t r2 = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::uint32_t c = counter.fetch_add(1, std::memory_order_relaxed);

    return base / fmt::format("slv-decompressed-{:016x}{:016x}{:08x}.tmp", r1, r2, c);
}

// RAII wrapper around std::FILE*.
class FileHandle
{
public:
    FileHandle() noexcept = default;
    explicit FileHandle(std::FILE *h) noexcept
        : mHandle(h)
    {
    }
    FileHandle(const FileHandle &) = delete;
    FileHandle &operator=(const FileHandle &) = delete;

    FileHandle(FileHandle &&other) noexcept
        : mHandle(other.mHandle)
    {
        other.mHandle = nullptr;
    }
    FileHandle &operator=(FileHandle &&other) noexcept
    {
        if (this != &other)
        {
            Close();
            mHandle = other.mHandle;
            other.mHandle = nullptr;
        }
        return *this;
    }
    ~FileHandle()
    {
        Close();
    }

    [[nodiscard]] std::FILE *Get() const noexcept
    {
        return mHandle;
    }
    [[nodiscard]] bool IsOpen() const noexcept
    {
        return mHandle != nullptr;
    }

    [[nodiscard]] std::FILE *Release() noexcept
    {
        return std::exchange(mHandle, nullptr);
    }

    void Close() noexcept
    {
        if (mHandle != nullptr)
        {
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory,cert-err33-c)
            (void)std::fclose(mHandle);
            mHandle = nullptr;
        }
    }

private:
    std::FILE *mHandle = nullptr;
};

// Collision error returned by exclusive temp-file creation.
constexpr int TEMP_FILE_COLLISION_ERRNO = EEXIST;

// Result of a single TryOpenExclusive attempt.
struct OpenExclusiveResult
{
    FileHandle handle;
    bool collided = false;
    int savedErrno = 0;
};

[[nodiscard]] OpenExclusiveResult TryOpenExclusive(const std::filesystem::path &path) noexcept
{
#ifdef _WIN32
    std::FILE *raw = nullptr;
    const errno_t err = ::_wfopen_s(&raw, path.native().c_str(), L"wbxN");
    if (err != 0 || raw == nullptr)
    {
        return OpenExclusiveResult{
            .handle = FileHandle(), .collided = err == TEMP_FILE_COLLISION_ERRNO, .savedErrno = err
        };
    }
    return OpenExclusiveResult{.handle = FileHandle(raw), .collided = false, .savedErrno = 0};
#else
    // O_CLOEXEC is POSIX.1-2008 and available on every supported
    // platform; still guarded in case a minimal platform lacks it.
    // The POSIX open flags are int by definition.
    // NOLINTBEGIN(bugprone-signed-bitwise)
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    // NOLINTEND(bugprone-signed-bitwise)
    // Use native path bytes and owner-only permissions.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg,cppcoreguidelines-pro-type-cstyle-cast,hicpp-vararg)
    const int fd = ::open(path.c_str(), flags, S_IRUSR | S_IWUSR);
    if (fd < 0)
    {
        const int savedErrno = errno;
        return OpenExclusiveResult{
            .handle = FileHandle(),
            .collided = savedErrno == TEMP_FILE_COLLISION_ERRNO,
            .savedErrno = savedErrno,
        };
    }
    std::FILE *raw = ::fdopen(fd, "wb");
    if (raw == nullptr)
    {
        const int savedErrno = errno;
        // Clean up the descriptor and newly created file.
        ::close(fd);
        std::error_code ignoreEc;
        std::filesystem::remove(path, ignoreEc);
        return OpenExclusiveResult{.handle = FileHandle(), .collided = false, .savedErrno = savedErrno};
    }
    return OpenExclusiveResult{.handle = FileHandle(raw), .collided = false, .savedErrno = 0};
#endif
}

// Create a unique temp file, retrying bounded name collisions.
[[nodiscard]] FileHandle OpenExclusiveWithRetry(std::filesystem::path &outPath)
{
    constexpr int MAX_ATTEMPTS = 8;
    int lastErrno = 0;
    std::filesystem::path lastPath;
    for (int attempt = 0; attempt < MAX_ATTEMPTS; ++attempt)
    {
        std::filesystem::path candidate = MakeTempPath();
        // Ownership moves on success; otherwise result closes it.
        // NOLINTNEXTLINE(clang-analyzer-unix.Stream)
        OpenExclusiveResult result = TryOpenExclusive(candidate);
        if (result.handle.IsOpen())
        {
            outPath = std::move(candidate);
            return std::move(result.handle);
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

} // namespace

TempFile::TempFile()
{
    FileHandle handle = OpenExclusiveWithRetry(mPath);
    mFile = handle.Release();
}

TempFile::~TempFile()
{
    if (mFile != nullptr)
    {
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory,cert-err33-c)
        (void)std::fclose(mFile);
    }
    // Best-effort: a leaked temp is a footprint issue, not a correctness one.
    std::error_code ec;
    std::filesystem::remove(mPath, ec);
}

void TempFile::Write(std::string_view bytes)
{
    if (bytes.empty())
    {
        return;
    }
    const std::size_t wrote = std::fwrite(bytes.data(), 1, bytes.size(), mFile);
    if (wrote != bytes.size())
    {
        throw IoError(
            fmt::format("Short write to temp file '{}' ({} of {} bytes)", PathToUtf8(mPath), wrote, bytes.size())
        );
    }
}

void TempFile::Close()
{
    const bool flushed = std::fflush(mFile) == 0;
    const int flushErrno = errno;
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory)
    const bool closed = std::fclose(mFile) == 0;
    const int closeErrno = errno;
    mFile = nullptr;
    if (!flushed || !closed)
    {
        throw IoError(
            fmt::format("Failed to flush temp file '{}'", PathToUtf8(mPath)),
            std::error_code(flushed ? closeErrno : flushErrno, std::generic_category())
        );
    }
}

} // namespace loglib::internal
