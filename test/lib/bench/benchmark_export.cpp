// Export benchmarks: JSON Lines, CSV, Markdown and snapshot export of every row, and JSON Lines export of rows in a
// shuffled order. These exports go to a sink that only counts, so the figures measure the serialization and not the
// disk. Two more write to a real file and wait for the disk, as an export of the application does. All of them report
// bytes per second of the output. See CONTRIBUTING.md ## Benchmarking.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/row_memory.hpp>

#include <loglib/core/stop_token.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/temp_dir.hpp>

#include <benchmark/benchmark.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numeric>
#include <random>
#include <string>
#include <string_view>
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

/** One export of every row to a file in the temporary folder, until the bytes are on the disk. */
void RegisterFileExport(const Tier &tier, const SharedExportTable &table, const char *label, ExportFormat format)
{
    const auto directory = std::make_shared<test_common::TempDir>("bench_export");
    RegisterLarge(
        std::string(label) + " export of " + CountText(tier.rows) + " rows to a file",
        tier,
        LargeBenchmark<ExportTable, std::uintmax_t>{
            .input = table,
            .run =
                [format, directory](ExportTable &fixture) {
                    fixture.ordered.format = format;
                    const std::filesystem::path path = directory->Path() / "export.out";
                    FileSink sink(path);
                    ExportRows(fixture.ordered, sink);
                    sink.Finish();
                    return std::filesystem::file_size(path);
                },
            .report =
                [format, rows = tier.rows](benchmark::State &state, ExportTable &fixture, const std::uintmax_t &bytes) {
                    CountingSink expected;
                    fixture.ordered.format = format;
                    ExportRows(fixture.ordered, expected);
                    if (bytes != expected.Bytes())
                    {
                        Fail(state, "the file has " + std::to_string(bytes) + " bytes");
                        return;
                    }
                    SetThroughput(state, rows, expected.Bytes());
                },
            .iterations = FAST_LARGE_ITERATIONS,
        }
    );
}

} // namespace

void RegisterExportBenchmarks()
{
    // An export takes about 5 microseconds a row, so the full tier uses a quarter of the rows of the other tables to
    // stay within the time of one benchmark. The smoke tier has the JSON Lines export.
    constexpr Tier EXPORT_TIER{.rows = 250'000, .suffix = ""};
    const SharedExportTable full = MakeSharedExportTable(EXPORT_TIER);
    RegisterExport(EXPORT_TIER, full, "JSON Lines", ExportFormat::JsonLines);
    RegisterExport(EXPORT_TIER, full, "CSV", ExportFormat::Csv);
    RegisterExport(EXPORT_TIER, full, "Markdown", ExportFormat::Markdown);
    RegisterExport(EXPORT_TIER, full, "Snapshot", ExportFormat::RawLines);
    RegisterExport(EXPORT_TIER, full, "JSON Lines (shuffled rows)", ExportFormat::JsonLines, true);

    RegisterFileExport(EXPORT_TIER, full, "JSON Lines", ExportFormat::JsonLines);
    RegisterFileExport(EXPORT_TIER, full, "Snapshot", ExportFormat::RawLines);

    const SharedExportTable smoke = MakeSharedExportTable(SMOKE_TIER);
    RegisterExport(SMOKE_TIER, smoke, "JSON Lines", ExportFormat::JsonLines);
}

} // namespace bench
