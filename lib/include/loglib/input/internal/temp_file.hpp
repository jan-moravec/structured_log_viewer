/**
 * @brief A temporary file that is deleted with its owner.
 *
 * The readers of compressed files write the decompressed bytes into one, so that they can be memory-mapped.
 *
 * This is part of the input module.
 */
#pragma once

#include <cstdio>
#include <filesystem>
#include <string_view>

namespace loglib::internal
{

/**
 * @brief A new file with a unique name in the system temporary directory, readable by its owner only.
 *
 * Write the content, call Close, then read the file at Path. The destructor removes it.
 */
class TempFile
{
public:
    /** @brief Creates and opens the file. Throws IoError on failure. */
    TempFile();
    ~TempFile();

    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;
    TempFile(TempFile &&) = delete;
    TempFile &operator=(TempFile &&) = delete;

    /** @brief Appends bytes. Throws IoError on a short write. Not valid after Close. */
    void Write(std::string_view bytes);

    /** @brief Flushes and closes the file, so that write failures surface here. Throws IoError. */
    void Close();

    [[nodiscard]] const std::filesystem::path &Path() const noexcept
    {
        return mPath;
    }

private:
    std::filesystem::path mPath;
    std::FILE *mFile = nullptr;
};

} // namespace loglib::internal
