// Fuzz target for the decompressors. The input is written to a temporary file and opened as a compressed log. The first
// bytes pick the codec, so one target covers gzip, bzip2, xz and zstd. A failure reported as a loglib::Error is a
// result. Any other exception is a finding.

#include "fuzz_common.hpp"
#include "fuzz_targets.hpp"

#include "loglib/core/error.hpp"
#include "loglib/input/decompressed_file.hpp"
#include "loglib/input/file_loading.hpp"

#include <test_common/temp_dir.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string_view>

namespace
{

namespace fs = std::filesystem;

/** The most output a run may produce. A bigger stream is a LimitError, which keeps a bomb cheap. */
constexpr std::size_t MAX_OUTPUT_BYTES = std::size_t{8} << 20U;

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
    // One directory for the whole run, because libFuzzer calls this millions of times. Each call overwrites the files.
    static const test_common::TempDir DIRECTORY("fuzz_decompress");
    static const fs::path INPUT = DIRECTORY.Path() / "input.bin";
    // The same bytes under the bundle extension go through the session bundle reader.
    static const fs::path BUNDLE = DIRECTORY.Path() / "input.slvbundle";
    const std::string_view bytes(reinterpret_cast<const char *>(data), size);
    test_common::WriteFile(INPUT, bytes);
    test_common::WriteFile(BUNDLE, bytes);

    (void)loglib::DecompressedFile::SniffCodec(INPUT);
    ExpectDocumentedFailures([] {
        (void)loglib::DecompressedFile::Open(INPUT, {.maxDecompressedBytes = MAX_OUTPUT_BYTES});
    });
    ExpectDocumentedFailures([] { (void)loglib::OpenFileSource(BUNDLE, {.maxDecompressedBytes = MAX_OUTPUT_BYTES}); });
    return 0;
}
