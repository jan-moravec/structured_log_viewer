// Export benchmarks: JSON Lines, CSV, Markdown and snapshot export of every row, JSON Lines export of rows in a
// shuffled order, and the session bundle write without compression. The exports go to a sink that only counts, so the
// figures measure the serialization and not the disk. The bundle write goes to a temporary file, so its figure includes
// writing and flushing that file. All of them report bytes per second of the output. See CONTRIBUTING.md ##
// Benchmarking.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/row_memory.hpp>

#include <loglib/core/stop_token.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/table/log_table.hpp>

#include <benchmark/benchmark.h>
#include <zstd.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numeric>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

using namespace loglib;
using namespace loglib_test;
using loglib::ExportFormat;
using loglib::ExportRequest;
using loglib::ExportRows;
using loglib::ExportSink;

namespace bench
{

namespace
{

/** Counts the bytes and the line breaks of an export and keeps nothing. */
class CountingSink final : public ExportSink
{
public:
    void Write(std::string_view bytes) override
    {
        mBytes += bytes.size();
        mLines += static_cast<std::size_t>(std::ranges::count(bytes, '\n'));
    }
    void Finish() override
    {
    }
    [[nodiscard]] std::size_t Bytes() const noexcept
    {
        return mBytes;
    }
    [[nodiscard]] std::size_t Lines() const noexcept
    {
        return mLines;
    }

private:
    std::size_t mBytes = 0;
    std::size_t mLines = 0;
};

/**
 * A loaded table with a request for every row and every column, in table order and in a fixed random order. A request
 * holds its rows in a vector, so it is built here and not in the timed part.
 */
struct ExportTable
{
    GeneratedJsonTable generated;
    ExportRequest ordered;
    ExportRequest shuffled;

    [[nodiscard]] const LogTable &Table() const
    {
        return generated.loaded->table;
    }
};

using SharedExportTable = std::shared_ptr<LazyInput<ExportTable>>;

SharedExportTable MakeSharedExportTable(const Tier &tier)
{
    return MakeLazy<ExportTable>([rows = tier.rows] {
        auto input = std::make_unique<ExportTable>();
        input->generated = LoadGeneratedJsonTable(rows, "bench_export.jsonl");
        const LogTable &table = input->Table();
        input->ordered.table = &table;
        input->ordered.includeAllFieldsForJson = true;
        input->ordered.includeHeaderRow = true;
        input->ordered.rows.resize(table.RowCount());
        std::iota(input->ordered.rows.begin(), input->ordered.rows.end(), std::size_t{0});
        input->ordered.columns.resize(table.ColumnCount());
        std::iota(input->ordered.columns.begin(), input->ordered.columns.end(), std::size_t{0});
        input->shuffled = input->ordered;
        // A fixed seed keeps the run repeatable.
        // NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp)
        std::mt19937_64 generator(42);
        std::ranges::shuffle(input->shuffled.rows, generator);
        return input;
    });
}

/** What one export wrote. */
struct ExportOutput
{
    std::size_t bytes = 0;
    std::size_t lines = 0;
};

/**
 * One export of every row, in table order or in a fixed random order. The header of a CSV adds one line and the header
 * and separator of a Markdown table add two.
 */
void RegisterExport(
    const Tier &tier, const SharedExportTable &table, const char *label, ExportFormat format, bool shuffled = false
)
{
    std::size_t headerLines = 0;
    if (format == ExportFormat::Csv)
    {
        headerLines = 1;
    }
    else if (format == ExportFormat::Markdown)
    {
        headerLines = 2;
    }
    RegisterLarge(
        std::string(label) + " export of " + CountText(tier.rows) + " rows",
        tier,
        LargeBenchmark<ExportTable, ExportOutput>{
            .input = table,
            .run =
                [format, shuffled](ExportTable &fixture) {
                    ExportRequest &request = shuffled ? fixture.shuffled : fixture.ordered;
                    request.format = format;
                    CountingSink sink;
                    ExportRows(request, sink);
                    return ExportOutput{.bytes = sink.Bytes(), .lines = sink.Lines()};
                },
            .report =
                [headerLines,
                 rows = tier.rows](benchmark::State &state, ExportTable & /*fixture*/, const ExportOutput &output) {
                    if (output.lines != rows + headerLines || output.bytes == 0)
                    {
                        Fail(
                            state,
                            "the export wrote " + std::to_string(output.lines) + " lines, expected " +
                                std::to_string(rows)
                        );
                        return;
                    }
                    SetThroughput(state, rows, output.bytes);
                    state.counters["output_MiB"] = static_cast<double>(output.bytes) / (1024.0 * 1024.0);
                },
        }
    );
}

/** A path in the temporary folder that is removed when it goes out of scope. */
class TempFile
{
public:
    TempFile()
    {
        static std::atomic<int> counter{0};
        mPath =
            std::filesystem::temp_directory_path() / ("slv_bench_export_" + std::to_string(++counter) + ".slvbundle");
    }
    ~TempFile()
    {
        std::error_code ec;
        std::filesystem::remove(mPath, ec);
    }
    TempFile(const TempFile &) = delete;
    TempFile &operator=(const TempFile &) = delete;
    TempFile(TempFile &&) = delete;
    TempFile &operator=(TempFile &&) = delete;

    [[nodiscard]] const std::filesystem::path &Path() const noexcept
    {
        return mPath;
    }

private:
    std::filesystem::path mPath;
};

/**
 * The session bundle write at the lowest zstd level, which stores almost every block as it is, so the figure is the
 * serialization and the framing and not the compressor.
 */
void RegisterBundleWrite(const Tier &tier, const SharedExportTable &table)
{
    RegisterLarge(
        "WriteSessionBundle " + CountText(tier.rows) + " JSON entries (no compression)",
        tier,
        LargeBenchmark<ExportTable, std::uintmax_t>{
            .input = table,
            .run =
                [](ExportTable &fixture) {
                    SessionBundleWriteOptions options;
                    options.compressionLevel = ZSTD_minCLevel();
                    options.totalWorkers = -1;
                    const TempFile destination;
                    WriteSessionBundle(
                        fixture.Table(),
                        LogConfiguration{.columns = fixture.Table().Layout().Columns()},
                        destination.Path(),
                        options
                    );
                    return std::filesystem::file_size(destination.Path());
                },
            .report =
                [rows = tier.rows](benchmark::State &state, ExportTable & /*fixture*/, const std::uintmax_t &bytes) {
                    if (bytes == 0)
                    {
                        Fail(state, "the bundle is empty");
                        return;
                    }
                    SetThroughput(state, rows, bytes);
                    state.counters["bundle_MiB"] = static_cast<double>(bytes) / (1024.0 * 1024.0);
                },
        }
    );
}

} // namespace

void RegisterExportBenchmarks()
{
    // An export takes about 5 microseconds a row, so the full tier uses a quarter of the rows of the other tables to
    // stay within the time of one benchmark. The smoke tier has the JSON Lines export.
    constexpr Tier EXPORT_TIER{.rows = 250'000};
    const SharedExportTable full = MakeSharedExportTable(EXPORT_TIER);
    RegisterExport(EXPORT_TIER, full, "JSON Lines", ExportFormat::JsonLines);
    RegisterExport(EXPORT_TIER, full, "CSV", ExportFormat::Csv);
    RegisterExport(EXPORT_TIER, full, "Markdown", ExportFormat::Markdown);
    RegisterExport(EXPORT_TIER, full, "Snapshot", ExportFormat::RawLines);
    RegisterExport(EXPORT_TIER, full, "JSON Lines (shuffled rows)", ExportFormat::JsonLines, true);
    RegisterBundleWrite(EXPORT_TIER, full);

    const SharedExportTable smoke = MakeSharedExportTable(SMOKE_TIER);
    RegisterExport(SMOKE_TIER, smoke, "JSON Lines", ExportFormat::JsonLines);
}

} // namespace bench
