// Session-bundle export / import benchmarks. Uses the same pinned-seed fixture as the parser benchmarks so
// run-over-run numbers are directly comparable. See CONTRIBUTING.md ## Benchmarking for the PR process.

#include <loglib_test/parse_only.hpp>

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_bundle_format.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
#include <test_common/temp_dir.hpp>

#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace bench
{

namespace
{

/**
 * 250'000 lines (about 43 MiB of JSONL). The write benchmark takes about a second per run, so a benchmark with its
 * warm-up and five repetitions stays within the time budget.
 */
constexpr std::size_t BUNDLE_RECORDS = 250'000;

/**
 * A large LogTable built from a JSON fixture with the same seed, timestamps and record shape as the parser
 * benchmarks. The fixture file stays alive because the table reads from it. Requires timezone init for the timestamp
 * columns.
 */
struct TableFixture
{
    std::unique_ptr<GeneratedLogFile> file;
    std::unique_ptr<LoadResult> loaded;
    std::size_t bytes = 0;
    std::size_t recordCount = 0;
    /** Where the write benchmarks put their bundle. */
    test_common::TempDir scratch{"bench_bundle"};

    LogTable &Table() const
    {
        return loaded->table;
    }
};

std::unique_ptr<TableFixture> BuildLargeJsonTable()
{
    auto fixture = std::make_unique<TableFixture>();
    fixture->file = std::make_unique<GeneratedLogFile>(
        "bench_session_bundle.jsonl",
        StreamedRecords{
            .count = BUNDLE_RECORDS,
            .seed = LARGE_FIXTURE_SEED,
            .timestamps = DeterministicBenchmarkTimestamps(),
        },
        test_common::JsonLines()
    );
    fixture->bytes = std::filesystem::file_size(fixture->file->Path());
    fixture->recordCount = fixture->file->RecordCount();

    InitializeTimezoneData();

    fixture->loaded = std::make_unique<LoadResult>(LoadFile(fixture->file->Path()));
    if (!fixture->loaded->errors.empty() || fixture->loaded->table.RowCount() != fixture->recordCount)
    {
        throw std::runtime_error("the bundle fixture did not load");
    }
    return fixture;
}

using SharedTable = std::shared_ptr<LazyInput<TableFixture>>;

struct BundleInput
{
    SharedTable table;
    // Encoded once at level 3 (writer default) so the read benchmark measures pure decode + rehydrate cost.
    test_common::TempDir directory{"bench_bundle_read"};
    std::filesystem::path bundlePath;
    std::size_t compressedBytes = 0;
};

struct BundleTextInput
{
    SharedTable table;
    // The rows of a bundle, decoded once to a plain text file.
    test_common::TempDir directory{"bench_bundle_text"};
    std::filesystem::path textPath;
};

/** Level 3 with the given number of zstd workers. A negative number compresses on the calling thread. */
SessionBundleWriteOptions WriteOptions(int workers = -1)
{
    SessionBundleWriteOptions opts;
    opts.compressionLevel = 3;
    opts.totalWorkers = workers;
    return opts;
}

/** Decodes a bundle and parses its rows; true when the metadata and the parse agree with the record count. */
bool DecodeAndParse(const std::filesystem::path &bundle, std::size_t recordCount)
{
    const OpenedFile decoded = OpenFileSource(bundle);
    if (decoded.bundle.value().rowCount != recordCount)
    {
        return false;
    }
    const ParseResult parsed = ParsePath(JsonSpec(), decoded.effectivePath);
    return parsed.errors.empty() && parsed.data.Lines().size() == recordCount;
}

/** Writes a bundle of the table with the columns of its layout. */
void WriteBundle(
    const TableFixture &fixture, const std::filesystem::path &path, const SessionBundleWriteOptions &options
)
{
    WriteSessionBundle(fixture.Table(), LogConfiguration{.columns = fixture.Table().Layout().Columns()}, path, options);
}

} // namespace

void RegisterSessionBundleBenchmarks()
{
    const SharedTable table = MakeLazy<TableFixture>(BuildLargeJsonTable);

    // Bundle-write throughput. Level 3 is the writer's default. The default number of workers is left to the writer.
    for (const auto &[name, workers] : {
             std::pair<const char *, int>{"WriteSessionBundle 250'000 JSON entries (level=3, single-threaded)", -1},
             std::pair<const char *, int>{"WriteSessionBundle 250'000 JSON entries (level=3, default workers)", 0},
         })
    {
        RegisterLarge(
            name,
            FULL_TIER,
            LargeBenchmark<TableFixture, std::uintmax_t>{
                .input = table,
                .run =
                    [workers](TableFixture &fixture) {
                        const std::filesystem::path dest = fixture.scratch.Path() / "bench.slvbundle";
                        WriteBundle(fixture, dest, WriteOptions(workers));
                        const std::uintmax_t size = std::filesystem::file_size(dest);
                        std::filesystem::remove(dest);
                        return size;
                    },
                .report =
                    [](benchmark::State &state, TableFixture &fixture, const std::uintmax_t &compressed) {
                        SetThroughput(state, fixture.recordCount, fixture.bytes);
                        state.counters["bundle_MiB"] = static_cast<double>(compressed) / (1024.0 * 1024.0);
                        state.counters["compression_ratio"] =
                            static_cast<double>(fixture.bytes) / static_cast<double>(compressed == 0 ? 1 : compressed);
                    },
            }
        );
    }

    // Bundle-read throughput.
    RegisterLarge(
        "Decompress and parse session bundle (250'000 JSON entries)",
        FULL_TIER,
        LargeBenchmark<BundleInput, bool>{
            .input = MakeLazy<BundleInput>([table] {
                auto input = std::make_unique<BundleInput>();
                input->table = table;
                input->bundlePath = input->directory.Path() / "bench.slvbundle";
                WriteBundle(table->Get(), input->bundlePath, WriteOptions());
                input->compressedBytes = std::filesystem::file_size(input->bundlePath);
                return input;
            }),
            .run = [](BundleInput &input) { return DecodeAndParse(input.bundlePath, input.table->Get().recordCount); },
            .report =
                [](benchmark::State &state, BundleInput &input, const bool &ok) {
                    if (!ok)
                    {
                        Fail(state, "the bundle did not decode to the written rows");
                        return;
                    }
                    const TableFixture &fixture = input.table->Get();
                    SetThroughput(state, fixture.recordCount, fixture.bytes);
                    state.counters["bundle_MiB"] = static_cast<double>(input.compressedBytes) / (1024.0 * 1024.0);
                },
            .iterations = FAST_LARGE_ITERATIONS,
        }
    );

    // The rows a bundle holds, decoded once in setup and parsed as plain text: the reference the bundle read is
    // compared with.
    RegisterLarge(
        "Parse text of the bundle rows (250'000 JSON entries)",
        FULL_TIER,
        LargeBenchmark<BundleTextInput, bool>{
            .input = MakeLazy<BundleTextInput>([table] {
                auto input = std::make_unique<BundleTextInput>();
                input->table = table;
                const std::filesystem::path bundlePath = input->directory.Path() / "bench.slvbundle";
                WriteBundle(table->Get(), bundlePath, WriteOptions());
                const OpenedFile decoded = OpenFileSource(bundlePath);
                input->textPath = input->directory.Path() / "bench.jsonl";
                std::filesystem::copy_file(decoded.effectivePath, input->textPath);
                return input;
            }),
            .run =
                [](BundleTextInput &input) {
                    const ParseResult parsed = ParsePath(JsonSpec(), input.textPath);
                    return parsed.errors.empty() && parsed.data.Lines().size() == input.table->Get().recordCount;
                },
            .report =
                [](benchmark::State &state, BundleTextInput &input, const bool &ok) {
                    if (!ok)
                    {
                        Fail(state, "the text did not parse to the written rows");
                        return;
                    }
                    const TableFixture &fixture = input.table->Get();
                    SetThroughput(state, fixture.recordCount, fixture.bytes);
                },
            .iterations = FAST_LARGE_ITERATIONS,
        }
    );

    // End-to-end round-trip: encode + decode back-to-back. Approximates the "share and re-open" user story so the
    // aggregate wall time is actionable.
    RegisterLarge(
        "Round-trip 250'000 JSON entries (write + read)",
        FULL_TIER,
        LargeBenchmark<TableFixture, bool>{
            .input = table,
            .run =
                [](TableFixture &fixture) {
                    const std::filesystem::path dest = fixture.scratch.Path() / "bench.slvbundle";
                    WriteBundle(fixture, dest, WriteOptions());
                    const bool ok = DecodeAndParse(dest, fixture.recordCount);
                    std::filesystem::remove(dest);
                    return ok;
                },
            .report =
                [](benchmark::State &state, TableFixture &fixture, const bool &ok) {
                    if (!ok)
                    {
                        Fail(state, "the round trip changed the rows");
                        return;
                    }
                    SetThroughput(state, fixture.recordCount, fixture.bytes);
                },
        }
    );
}

} // namespace bench
