/**
 * @brief A file that the library creates under a unique name, writes, and then either moves over a destination or
 * deletes.
 *
 * Every file loglib writes goes through it. A configuration, an export or a session bundle is written to a sibling of
 * its destination and moved over it only when all of it is on disk, so a crash, a full disk or a cancelled export never
 * leaves a partial file at the destination. A decompressed log is written to the system temporary folder and deleted
 * when its reader goes away. The file is always created new, so two writers never share one, and it is removed by the
 * destructor unless it was moved.
 *
 * This is part of the core module. The config, input and output modules use it.
 */
#pragma once

#include "loglib/core/internal/file_busy_retry.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string_view>

namespace loglib::internal
{

/**
 * @brief A new file under a unique name, open for buffered binary writing.
 *
 * Write the content, then call ReplaceDestination to move it over its destination, or Close to keep it where it is for
 * reading. The destructor closes the file if it is still open and deletes it unless ReplaceDestination succeeded. The
 * file is never one that existed before: a name that is taken is retried with a new one a few times.
 */
class TempFile
{
public:
    /**
     * @brief Creates a file in the system temporary folder that only its owner can read, for scratch data such as a
     * decompressed log. Throws IoError on failure.
     */
    TempFile();

    /**
     * @brief Creates a sibling of destination, named after it, for a write that will replace destination. A sibling is
     * on the same volume, so the final rename is atomic. Throws IoError on failure.
     */
    explicit TempFile(const std::filesystem::path &destination);

    ~TempFile();

    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;
    TempFile(TempFile &&) = delete;
    TempFile &operator=(TempFile &&) = delete;

    /** @brief Appends bytes. Throws IoError on a short write. Not valid after Close or ReplaceDestination. */
    void Write(std::string_view bytes);

    /** @brief Flushes and closes the file, so that write failures surface here. Throws IoError. The file stays. */
    void Close();

    /**
     * @brief Flushes the file to disk, closes it and renames it over destination, retrying while Windows reports the
     * destination as busy for up to busyTimeout. On failure the file is deleted and IoError says why, naming the usual
     * Windows causes. On success the destructor deletes nothing.
     */
    void ReplaceDestination(
        const std::filesystem::path &destination, std::chrono::milliseconds busyTimeout = DEFAULT_BUSY_RETRY_TIMEOUT
    );

    /** @brief The path of the file. */
    [[nodiscard]] const std::filesystem::path &Path() const noexcept
    {
        return mPath;
    }

private:
    /** @brief Creates prefix, then 40 hex digits, then ".tmp" in directory. ownerOnly sets mode 0600 on POSIX. */
    TempFile(const std::filesystem::path &directory, const std::filesystem::path &prefix, bool ownerOnly);

    std::filesystem::path mPath;
    std::FILE *mFile = nullptr;
    bool mReplaced = false;
    /**
     * @brief Set when the file will be flushed to the disk at the end. The disk then starts on each part while the next
     * one is produced, and the flush has less to wait for.
     */
    bool mWriteEarly = false;
    /** @brief The number of bytes written, and how many of them the disk was asked to start on. */
    std::uint64_t mWritten = 0;
    std::uint64_t mStarted = 0;
};

} // namespace loglib::internal
