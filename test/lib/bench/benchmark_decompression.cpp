// Decompression benchmark for DecompressedFile. Measures end-to-end DecompressedFile + ParseFile
// on a JSONL fixture per codec against the uncompressed baseline. The figures are MB/s of the file that is read: the
// compressed size for a codec, the plain size for the baseline. See CONTRIBUTING.md ## Benchmarking.

#include <loglib_test/parse_only.hpp>

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/sources.hpp>

#include <loglib/input/decompressed_file.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/parse/parse.hpp>

#include <test_common/compress.hpp>
#include <test_common/temp_dir.hpp>

#include <benchmark/benchmark.h>

#include <lzma.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

using namespace loglib_test;

using loglib::DecompressedFile;
using loglib::LoadFile;
using loglib::LoadResult;
using loglib::ParseFile;
using test_common::Codec;
using test_common::Compress;

namespace bench
{

namespace
{

/**
 * 250'000 lines, about 43 MiB of JSONL. Large enough for the multi-threaded xz decoder to see several blocks, small
 * enough that the slowest codec (bzip2) stays within the time budget of a benchmark.
 */
constexpr std::size_t BENCH_LINE_COUNT = 250'000;

/**
 * A multi-block .xz stream (equivalent to xz -T <N>). lzma_stream_encoder_mt writes block headers with the compressed
 * size filled in, which the multi-threaded decoder needs: it decodes a single-block stream, as Compress makes one, on
 * one thread.
 */
std::string CompressXzMultiBlock(std::string_view bytes)
{
    std::uint32_t threads = ::lzma_cputhreads();
    if (threads == 0)
    {
        threads = 2; // >=2 blocks so the MT decoder has work to split
    }
    lzma_mt mt = {};
    mt.threads = threads;
    mt.preset = 1; // the level of the single-block file, so the sizes stay comparable
    mt.check = LZMA_CHECK_CRC64;
    lzma_stream stream = LZMA_STREAM_INIT;
    if (::lzma_stream_encoder_mt(&stream, &mt) != LZMA_OK)
    {
        throw std::runtime_error("could not start the xz encoder");
    }

    std::string out;
    std::array<std::uint8_t, 256UZ * 1024UZ> chunk{};
    stream.next_in = reinterpret_cast<const std::uint8_t *>(bytes.data());
    stream.avail_in = bytes.size();
    lzma_ret result = LZMA_OK;
    while (result == LZMA_OK)
    {
        stream.next_out = chunk.data();
        stream.avail_out = chunk.size();
        result = ::lzma_code(&stream, LZMA_FINISH);
        out.append(reinterpret_cast<const char *>(chunk.data()), chunk.size() - stream.avail_out);
    }
    ::lzma_end(&stream);
    if (result != LZMA_STREAM_END)
    {
        throw std::runtime_error("could not compress to xz");
    }
    return out;
}

using CompressFn = std::string (*)(std::string_view);

/** One compressed copy of the plain file, removed when the benchmark is done. */
struct CodecFixture
{
    SharedLogFile plain;
    test_common::TempDir directory{"bench_decompression"};
    std::filesystem::path compressed;
    std::size_t compressedBytes = 0;
};

void SetDecompressionCounters(benchmark::State &state, std::size_t readBytes, std::size_t plainBytes)
{
    SetThroughput(state, BENCH_LINE_COUNT, readBytes);
    constexpr double MIB = 1024.0 * 1024.0;
    state.counters["read_MiB"] = static_cast<double>(readBytes) / MIB;
    state.counters["uncompressed_MiB"] = static_cast<double>(plainBytes) / MIB;
}

/** Throws unless the run saw every line of the plain file. */
void CheckLines(std::size_t lines)
{
    if (lines != BENCH_LINE_COUNT)
    {
        throw std::runtime_error(
            "parsed " + std::to_string(lines) + " lines, expected " + std::to_string(BENCH_LINE_COUNT)
        );
    }
}

/** A benchmark that reads the plain file itself; run returns the number of lines or rows it read. */
void RegisterPlain(
    const std::string &name, const SharedLogFile &plain, std::function<std::size_t(const std::filesystem::path &)> read
)
{
    RegisterLarge(
        name,
        FULL_TIER,
        LargeBenchmark<GeneratedLogFile, std::size_t>{
            .input = plain,
            .run = [read = std::move(read)](GeneratedLogFile &file) { return read(file.Path()); },
            .report =
                [](benchmark::State &state, GeneratedLogFile &file, const std::size_t &lines) {
                    CheckLines(lines);
                    const std::size_t bytes = std::filesystem::file_size(file.Path());
                    SetDecompressionCounters(state, bytes, bytes);
                },
            .iterations = FAST_LARGE_ITERATIONS,
        }
    );
}

void RegisterCodec(
    const std::string &name, const SharedLogFile &plain, const std::string &suffix, CompressFn compress, int iterations
)
{
    RegisterLarge(
        name,
        FULL_TIER,
        LargeBenchmark<CodecFixture, std::size_t>{
            .input = MakeLazy<CodecFixture>([plain, suffix, compress] {
                auto fixture = std::make_unique<CodecFixture>();
                fixture->plain = plain;
                const std::string bytes = compress(test_common::ReadFile(plain->Get().Path()));
                fixture->compressed = fixture->directory.Write("decompression_fixture" + suffix, bytes);
                fixture->compressedBytes = bytes.size();
                return fixture;
            }),
            .run =
                [](CodecFixture &fixture) {
                    const DecompressedFile file = DecompressedFile::Open(fixture.compressed, {});
                    if (!file.WasDecompressed())
                    {
                        throw std::runtime_error("the file was not decompressed");
                    }
                    return ParsePath(JsonSpec(), file.EffectivePath()).data.Lines().size();
                },
            .report =
                [](benchmark::State &state, CodecFixture &fixture, const std::size_t &lines) {
                    CheckLines(lines);
                    SetDecompressionCounters(
                        state, fixture.compressedBytes, std::filesystem::file_size(fixture.plain->Get().Path())
                    );
                },
            .iterations = iterations,
        }
    );
}

} // namespace

void RegisterDecompressionBenchmarks()
{
    const SharedLogFile plain = LargeLogFile(LogFileFormat::Json, BENCH_LINE_COUNT);

    // Baseline: parser cost on the uncompressed file, for reading codec overhead off the numbers below.
    RegisterPlain("Baseline: ParseFile on uncompressed JSONL", plain, [](const std::filesystem::path &path) {
        return ParsePath(JsonSpec(), path).data.Lines().size();
    });

    // The same file through the path the GUI and slp use: open, detect, parse into a typed table and finish. Its
    // figure is the reference for the table path, not a replacement for the parse-only baseline above.
    RegisterPlain("LoadFile on uncompressed JSONL", plain, [](const std::filesystem::path &path) {
        const LoadResult loaded = LoadFile(path);
        return loaded.table.RowCount();
    });

    // The iteration counts follow the cost of a run: bzip2 takes over a second, single-block xz a few hundred
    // milliseconds, the others well under 150 ms.
    RegisterCodec(
        "Decompress + parse (gzip)",
        plain,
        ".jsonl.gz",
        [](std::string_view bytes) { return Compress(Codec::Gzip, bytes); },
        FAST_LARGE_ITERATIONS
    );
    RegisterCodec(
        "Decompress + parse (bzip2)",
        plain,
        ".jsonl.bz2",
        [](std::string_view bytes) { return Compress(Codec::Bzip2, bytes); },
        1
    );
    // Single-block .xz: MT decoder falls back to ST here (baseline). Level 1 keeps the compression time reasonable.
    RegisterCodec(
        "Decompress + parse (xz, single-block)",
        plain,
        ".jsonl.xz",
        [](std::string_view bytes) { return Compress(Codec::Xz, bytes, 1); },
        2
    );
    // Multi-block .xz: exercises the MT decoder path. Kept apart from the single-block fixture so the ST baseline stays
    // comparable.
    RegisterCodec(
        "Decompress + parse (xz, multi-block/MT)", plain, ".jsonl.mt.xz", &CompressXzMultiBlock, FAST_LARGE_ITERATIONS
    );
    RegisterCodec(
        "Decompress + parse (zstd)",
        plain,
        ".jsonl.zst",
        [](std::string_view bytes) { return Compress(Codec::Zstd, bytes); },
        FAST_LARGE_ITERATIONS
    );
}

} // namespace bench
