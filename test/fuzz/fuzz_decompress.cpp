// Fuzz target for the decompressors. The input is written to a temporary file and opened as a compressed log. The first
// bytes pick the codec, so one target covers gzip, bzip2, xz and zstd. A failure reported as a loglib::Error is a
// result. Any other exception is a finding.

#include "fuzz_common.hpp"
#include "fuzz_targets.hpp"

#include "loglib/core/error.hpp"
#include "loglib/input/decompressed_file.hpp"
#include "loglib/input/file_loading.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

namespace
{

namespace fs = std::filesystem;

/** @brief The most output a run may produce. A bigger stream is a LimitError, which keeps a bomb cheap. */
constexpr std::size_t MAX_OUTPUT_BYTES = std::size_t{8} << 20U;

/** @brief A temporary file that is removed when it goes out of scope. */
class TempFile
{
public:
    explicit TempFile(fs::path path)
        : mPath(std::move(path))
    {
    }

    ~TempFile()
    {
        std::error_code ignored;
        fs::remove(mPath, ignored);
    }

    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;

    [[nodiscard]] const fs::path &Path() const noexcept
    {
        return mPath;
    }

private:
    fs::path mPath;
};

fs::path UniqueInputPath()
{
    // One name per process, so several fuzzing processes can share the temporary directory.
    static const std::string NAME = "slv-fuzz-decompress-" + std::to_string(std::random_device{}()) + ".bin";
    return fs::temp_directory_path() / NAME;
}

template <typename Read> void ExpectDocumentedFailures(Read read)
{
    try
    {
        read();
    }
    catch (const loglib::Error &) // NOLINT(bugprone-empty-catch)
    {
        // IoError, FormatError or LimitError: the documented results for bad input.
    }
}

} // namespace

int loglib::fuzz::FuzzDecompress(const std::uint8_t *data, std::size_t size)
{
    const TempFile input(UniqueInputPath());
    // The same bytes under the bundle extension go through the session bundle reader.
    const TempFile bundle(fs::path(UniqueInputPath()).replace_extension(".slvbundle"));
    for (const fs::path &path : {input.Path(), bundle.Path()})
    {
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
    }

    (void)loglib::DecompressedFile::SniffCodec(input.Path());
    ExpectDocumentedFailures([&input] {
        (void)loglib::DecompressedFile::Open(input.Path(), {.maxDecompressedBytes = MAX_OUTPUT_BYTES});
    });
    ExpectDocumentedFailures([&bundle] {
        (void)loglib::OpenFileSource(bundle.Path(), {.maxDecompressedBytes = MAX_OUTPUT_BYTES});
    });
    return 0;
}
