/**
 * @brief A scratch directory that a test owns, and helpers to write a file and read it back.
 *
 * Many tests need a real file on disk. TempDir makes a directory with a unique name under the system temp folder,
 * so tests that run in parallel do not collide, and removes it when the test ends. ReadFile, WriteFile and AppendFile
 * work on a whole file in binary mode. All are header-only, so every test target gets the same behavior.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace test_common
{

/** @brief Reads a whole file in binary mode. Throws std::runtime_error when it cannot be opened. */
[[nodiscard]] inline std::string ReadFile(const std::filesystem::path &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open())
    {
        throw std::runtime_error("ReadFile: could not open " + path.string());
    }
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

namespace detail
{

/** @brief Writes bytes to a file that is opened in the given mode, and throws when that fails. */
inline void WriteBytes(const std::filesystem::path &path, std::string_view contents, std::ios::openmode mode)
{
    std::ofstream out(path, std::ios::binary | mode);
    if (!out.is_open())
    {
        throw std::runtime_error("WriteFile: could not open " + path.string());
    }
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.close();
    if (!out.good())
    {
        throw std::runtime_error("WriteFile: write failed for " + path.string());
    }
}

} // namespace detail

/** @brief Writes a whole file in binary mode, replacing what was there. Throws std::runtime_error on failure. */
inline void WriteFile(const std::filesystem::path &path, std::string_view contents)
{
    detail::WriteBytes(path, contents, std::ios::trunc);
}

/** @brief Adds bytes to the end of a file in binary mode. Throws std::runtime_error on failure. */
inline void AppendFile(const std::filesystem::path &path, std::string_view contents)
{
    detail::WriteBytes(path, contents, std::ios::app);
}

/**
 * @brief A scratch directory under the system temp directory, removed when the object goes away.
 *
 * Each instance owns a subdirectory with a unique suffix, so parallel test runs do not collide. The removal is best
 * effort. A failed cleanup leaves a temp directory behind and nothing else.
 */
class TempDir
{
public:
    /** @brief Creates the directory. The label becomes part of its name, which helps when one is left behind. */
    explicit TempDir(std::string_view label = "tmp")
    {
        auto base = std::filesystem::temp_directory_path();
        std::random_device rd;
        std::mt19937_64 gen(rd());
        const std::uint64_t suffix = gen();
        mPath = base / (std::string("loglib_") + std::string(label) + "_test_" + std::to_string(suffix));
        std::error_code ec;
        std::filesystem::create_directories(mPath, ec);
        if (ec)
        {
            throw std::runtime_error("TempDir: failed to create scratch dir: " + mPath.string());
        }
    }

    // NOLINTNEXTLINE(bugprone-exception-escape)
    ~TempDir() noexcept
    {
        std::error_code ec;
        std::filesystem::remove_all(mPath, ec);
    }

    TempDir(const TempDir &) = delete;
    TempDir &operator=(const TempDir &) = delete;
    TempDir(TempDir &&) = delete;
    TempDir &operator=(TempDir &&) = delete;

    /** @brief The scratch directory. Build a file name in it with the slash operator when Write is too coarse. */
    [[nodiscard]] const std::filesystem::path &Path() const noexcept
    {
        return mPath;
    }

    /**
     * @brief Writes the contents to a file of the given name in the directory and returns its path.
     *
     * The file is written in binary mode, so line endings are not translated. Throws std::runtime_error when the file
     * cannot be opened or written, so a test shows the reason instead of reading an empty file.
     */
    [[nodiscard]] std::filesystem::path Write(const std::string &name, std::string_view contents) const
    {
        const auto path = mPath / name;
        WriteFile(path, contents);
        return path;
    }

private:
    std::filesystem::path mPath;
};

/**
 * @brief Returns whether a temporary sibling of path exists: a file in its folder that starts with its name and ends in
 * .tmp.
 */
inline bool HasTempSiblings(const std::filesystem::path &path)
{
    const std::filesystem::path parent = path.parent_path();
    std::error_code error;
    if (!std::filesystem::exists(parent, error))
    {
        return false;
    }
    const std::string basename = path.filename().string();
    const std::filesystem::directory_iterator iter(parent, error);
    return std::ranges::any_of(iter, [&basename](const std::filesystem::directory_entry &entry) {
        const std::string name = entry.path().filename().string();
        return name != basename && name.starts_with(basename) && name.ends_with(".tmp");
    });
}

} // namespace test_common
