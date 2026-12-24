// The gigabyte tier: loading a service log of about 1 GB and working with it, which is the size where a slow step is
// felt. It takes about a minute, writes several gigabytes to the temporary folder, and runs only when asked for:
// ctest --preset release-benchmark-1gb. See CONTRIBUTING.md ## Benchmarking.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/format_specs.hpp>
#include <loglib_test/row_compare_helpers.hpp>

#include <loglib/config/filter_expression.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/temp_dir.hpp>

#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h, which it needs.
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

using namespace loglib;
using namespace loglib_test;

namespace bench
{

namespace
{

/** The most memory the process has used so far, in bytes. It counts the pages of the mapped log file too. */
double PeakMemoryBytes()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) == 0)
    {
        return 0.0;
    }
    return static_cast<double>(counters.PeakWorkingSetSize);
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0)
    {
        return 0.0;
    }
#ifdef __APPLE__
    constexpr double BYTES_PER_UNIT = 1.0;
#else
    constexpr double BYTES_PER_UNIT = 1024.0;
#endif
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access): glibc declares the field in a union.
    return static_cast<double>(usage.ru_maxrss) * BYTES_PER_UNIT;
#endif
}

/** The loaded log that the sorts, the filter and the exports share. The table reads from the file, so it holds both. */
struct LoadedLog
{
    SharedLogFile file;
    std::unique_ptr<LoadResult> loaded;
    std::vector<std::size_t> rows;

    [[nodiscard]] const LogTable &Table() const
    {
        return loaded->table;
    }

    [[nodiscard]] std::size_t Column(const std::string &header) const
    {
        for (std::size_t column = 0; column < Table().ColumnCount(); ++column)
        {
            if (Table().ColumnHeader(column) == header)
            {
                return column;
            }
        }
        throw std::runtime_error("the service log has no column " + header);
    }
};

using SharedLoadedLog = std::shared_ptr<LazyInput<LoadedLog>>;

void RegisterLoad()
{
    struct Loaded
    {
        std::size_t rows = 0;
        double peakMemoryBytes = 0.0;
    };
    RegisterLarge(
        "LoadFile on a service log",
        GIGABYTE_TIER,
        LargeBenchmark<GeneratedLogFile, Loaded>{
            .input = ServiceLogFile(GIGABYTE_TIER.rows),
            .run =
                [](GeneratedLogFile &file) {
                    const LoadResult loaded = LoadFile(file.Path());
                    return Loaded{.rows = loaded.table.RowCount(), .peakMemoryBytes = PeakMemoryBytes()};
                },
            .report =
                [](benchmark::State &state, GeneratedLogFile &file, const Loaded &loaded) {
                    if (loaded.rows != file.RecordCount())
                    {
                        Fail(state, "loaded " + std::to_string(loaded.rows) + " rows");
                        return;
                    }
                    SetThroughput(state, loaded.rows, std::filesystem::file_size(file.Path()));
                    // This is the first benchmark of the tier, so the peak is that of the load.
                    // scripts/bench_compare.py compares counters with "bytes" in their name.
                    state.counters["peak_memory_bytes"] = loaded.peakMemoryBytes;
                },
        }
    );
}

void RegisterSort(const SharedLoadedLog &log, const std::string &header)
{
    RegisterLarge(
        "Sort by " + header,
        GIGABYTE_TIER,
        LargeBenchmark<LoadedLog, std::vector<std::size_t>>{
            .input = log,
            .run =
                [header](LoadedLog &input) {
                    return SortPermutationByColumn(
                        input.Table(), std::span<const std::size_t>{input.rows}, input.Column(header), true
                    );
                },
            .report =
                [header](benchmark::State &state, LoadedLog &input, const std::vector<std::size_t> &permutation) {
                    const std::size_t column = input.Column(header);
                    bool ordered = permutation.size() == input.rows.size();
                    for (std::size_t i = 1; ordered && i < permutation.size(); ++i)
                    {
                        ordered = CompareRows(input.Table(), permutation[i - 1], permutation[i], column) <= 0;
                    }
                    if (!ordered)
                    {
                        Fail(state, "the permutation is not sorted");
                        return;
                    }
                    SetThroughput(state, permutation.size());
                },
        }
    );
}

void RegisterFilter(const SharedLoadedLog &log)
{
    RegisterLarge(
        "Filter by text in the message",
        GIGABYTE_TIER,
        LargeBenchmark<LoadedLog, std::size_t>{
            .input = log,
            .run =
                [](LoadedLog &input) {
                    FilterExpression expression;
                    FilterCondition condition;
                    condition.columnKeys = {"message"};
                    condition.test = TextCondition{.match = TextMatch::Contains, .pattern = "timeout"};
                    expression.node = FilterExpression::Leaf{std::move(condition)};
                    return FilterAcceptedRows(input.Table(), CompileFilter(expression, input.Table())).size();
                },
            .report =
                [](benchmark::State &state, LoadedLog &input, const std::size_t &accepted) {
                    if (accepted == 0 || accepted >= input.rows.size())
                    {
                        Fail(state, "the filter accepted none or all of the rows");
                        return;
                    }
                    SetThroughput(state, input.rows.size());
                    state.counters["accepted"] = static_cast<double>(accepted);
                },
        }
    );
}

/** An export to a file, which includes the time until the bytes are on the disk. */
void RegisterFileExport(const SharedLoadedLog &log, const std::string &label, ExportFormat format)
{
    const auto directory = std::make_shared<test_common::TempDir>("bench_export");
    RegisterLarge(
        label + " export to a file",
        GIGABYTE_TIER,
        LargeBenchmark<LoadedLog, std::uintmax_t>{
            .input = log,
            .run =
                [format, directory](LoadedLog &input) {
                    ExportRequest request;
                    request.format = format;
                    request.table = &input.Table();
                    request.includeAllFieldsForJson = true;
                    request.rows = input.rows;
                    request.columns.resize(input.Table().ColumnCount());
                    std::iota(request.columns.begin(), request.columns.end(), std::size_t{0});
                    const std::filesystem::path path = directory->Path() / "export.out";
                    FileSink sink(path);
                    ExportRows(request, sink);
                    sink.Finish();
                    return std::filesystem::file_size(path);
                },
            .report =
                [directory](benchmark::State &state, LoadedLog &input, const std::uintmax_t &bytes) {
                    std::filesystem::remove(directory->Path() / "export.out");
                    if (bytes < input.rows.size())
                    {
                        Fail(state, "the export wrote " + std::to_string(bytes) + " bytes");
                        return;
                    }
                    SetThroughput(state, input.rows.size(), static_cast<std::size_t>(bytes));
                },
        }
    );
}

} // namespace

void RegisterGigabyteBenchmarks()
{
    RegisterLoad();
    RegisterStreaming(
        "Stream a service log to LogTable, 1 thread",
        GIGABYTE_TIER,
        ServiceLogFile(GIGABYTE_TIER.rows),
        JsonSpec(),
        StreamingOptions{.iterations = 1, .threads = 1}
    );

    const SharedLoadedLog log = MakeLazy<LoadedLog>([file = ServiceLogFile(GIGABYTE_TIER.rows)] {
        auto input = std::make_unique<LoadedLog>();
        input->file = file;
        input->loaded = std::make_unique<LoadResult>(LoadFile(file->Get().Path()));
        input->rows.resize(input->Table().RowCount());
        std::iota(input->rows.begin(), input->rows.end(), std::size_t{0});
        return input;
    });
    RegisterSort(log, "level");
    RegisterSort(log, "http.duration_ms");
    RegisterSort(log, "http.path");
    RegisterSort(log, "message");
    RegisterFilter(log);
    RegisterFileExport(log, "JSON Lines", ExportFormat::JsonLines);
    RegisterFileExport(log, "Snapshot", ExportFormat::RawLines);
}

} // namespace bench
