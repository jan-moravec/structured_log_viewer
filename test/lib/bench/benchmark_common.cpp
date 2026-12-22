// Definitions of the shared benchmark helpers declared in benchmark_common.hpp.

#include "benchmark_common.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib_test/row_memory.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>
#include <loglib_test/time_zones.hpp>

#include <benchmark/benchmark.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// psapi.h needs windows.h above it.
#include <psapi.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace bench
{

namespace
{

/** Set by Fail, read by AnyFailure. */
std::atomic<bool> &FailureFlag()
{
    static std::atomic<bool> failed{false};
    return failed;
}

/** The input of one streaming benchmark and what its untimed first run measured. */
struct StreamingInput
{
    StreamingFixture fixture;
    std::shared_ptr<const loglib::LogConfiguration> configuration;
    std::size_t bytes = 0;
    std::size_t rows = 0;
    StreamingRunResult probe;
};

} // namespace

std::string CountText(std::size_t count)
{
    std::string digits = std::to_string(count);
    std::string text;
    for (std::size_t i = 0; i < digits.size(); ++i)
    {
        if (i != 0 && (digits.size() - i) % 3 == 0)
        {
            text += '\'';
        }
        text += digits[i];
    }
    return text;
}

std::string TierName(const std::string &name, const Tier &tier)
{
    return tier.smoke ? name + " (smoke)" : name;
}

void Fail(benchmark::State &state, const std::string &message)
{
    FailureFlag().store(true);
    state.SkipWithError(message);
}

bool AnyFailure()
{
    return FailureFlag().load();
}

void RegisterSmall(
    const std::string &name, const Tier &tier, std::function<void(benchmark::State &)> fn, benchmark::TimeUnit unit
)
{
    benchmark::RegisterBenchmark(TierName(name, tier), std::move(fn))
        ->Unit(unit)
        ->MinTime(tier.smallMinTimeSeconds)
        ->Repetitions(tier.smallRepetitions)
        ->ReportAggregatesOnly(true)
        ->UseRealTime();
}

std::size_t SamplePeakWorkingSetBytes()
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), &counters, sizeof(counters)) != 0)
    {
        return static_cast<std::size_t>(counters.PeakWorkingSetSize);
    }
    return 0;
#elif defined(__unix__) || defined(__APPLE__)
    rusage usage{};
    if (::getrusage(RUSAGE_SELF, &usage) == 0)
    {
#ifdef __APPLE__
        // Darwin reports ru_maxrss in bytes. The system rusage layout
        // wraps the field through a glibc-style union on some platforms,
        // so the union-access lint is unavoidable here.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        return static_cast<std::size_t>(usage.ru_maxrss);
#else
        // Linux/BSDs report ru_maxrss in kilobytes; see the macOS
        // branch above for the union-access NOLINT rationale.
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-union-access)
        return static_cast<std::size_t>(usage.ru_maxrss) * 1024U;
#endif
    }
    return 0;
#else
    return 0;
#endif
}

loglib::KeyIndex &StreamSink::Keys()
{
    return table->Keys();
}

void StreamSink::OnBatch(loglib::RowBatch batch)
{
    const std::size_t lines = batch.lines.size();
    const auto start = std::chrono::steady_clock::now();
    loglib_test::AppendFixtureBatch(*table, std::move(batch));
    appendTotal += std::chrono::steady_clock::now() - start;
    ++appendBatches;
    appendLines += lines;
}

void StreamSink::OnFinished(bool /*cancelled*/)
{
}

std::shared_ptr<const loglib::LogConfiguration> MakeTimestampConfiguration()
{
    loglib::LogConfiguration baseConfig;
    loglib::Column timestampColumn;
    timestampColumn.header = "timestamp";
    timestampColumn.keys = {"timestamp"};
    timestampColumn.type = loglib::ColumnType::Time;
    timestampColumn.parseFormats = {"%FT%T"};
    timestampColumn.printFormat = "%F %H:%M:%S";
    baseConfig.columns.push_back(std::move(timestampColumn));
    return std::make_shared<loglib::LogConfiguration>(std::move(baseConfig));
}

StreamingRunResult RunStreamingFlow(
    const std::filesystem::path &logPath,
    const std::shared_ptr<const loglib::LogConfiguration> &configuration,
    const ParserStreamFn &parserStream,
    bool captureMemory
)
{
    StreamingRunResult result;

    const std::size_t peakBefore = captureMemory ? SamplePeakWorkingSetBytes() : 0;

    const auto start = std::chrono::steady_clock::now();
    {
        loglib::LogTable table{loglib::ColumnLayout(configuration->columns)};
        // The benchmarks measure parsing in the machine's zone, as the application does.
        table.SetTimeSettings(
            {.displayZone = loglib_test::TestTimeZone(), .sourceTime = {.zone = loglib_test::TestTimeZone()}}
        );

        // Mirror MainWindow::OpenJsonStreaming: the parser borrows the
        // same FileLineSource the table owns, so the delivery stage's offsets and
        // owned-string arena land in the FileLineSource value accesses read
        // from. Splitting them would dangle LogValues and under-count
        // the row memory.
        auto sourceForTable = std::make_unique<loglib::FileLineSource>(logPath);
        loglib::FileLineSource *parseSource = sourceForTable.get();
        table.AddSource(std::move(sourceForTable));

        StreamSink sink;
        sink.table = &table;

        loglib::ParserOptions opts;
        opts.columns = configuration->columns;
        opts.sourceTime.zone = table.TimeSettings().sourceTime.zone;

        parserStream(*parseSource, sink, opts);

        result.appendTotal = sink.appendTotal;
        result.appendBatches = sink.appendBatches;
        result.appendLines = sink.appendLines;
        result.rowCount = table.RowCount();

        if (captureMemory)
        {
            // Sample inside the LogTable scope; sampling after ~LogTable
            // would skew the working-set delta.
            result.memory = loglib_test::MeasureRowMemory(table);
            const std::size_t peakAfter = SamplePeakWorkingSetBytes();
            result.peakWorkingSetBytes = peakAfter;
            result.peakWorkingSetDeltaBytes = peakAfter > peakBefore ? peakAfter - peakBefore : 0;
            result.memoryCaptured = true;
        }
    }
    result.elapsed = std::chrono::steady_clock::now() - start;
    return result;
}

std::shared_ptr<const loglib::LogConfiguration> DetectedConfiguration(const std::filesystem::path &path)
{
    const loglib::LoadResult loaded = loglib::LoadFile(path);
    auto configuration = std::make_shared<loglib::LogConfiguration>();
    configuration->columns = loaded.table.Layout().Columns();
    return configuration;
}

void RegisterStreaming(
    const std::string &name, const Tier &tier, std::function<StreamingFixture()> makeFixture, StreamingOptions options
)
{
    RegisterLarge<StreamingInput>(
        name,
        tier,
        [makeFixture = std::move(makeFixture), declaredConfiguration = options.declaredConfiguration] {
            auto input = std::make_unique<StreamingInput>();
            input->fixture = makeFixture();
            input->bytes = std::filesystem::file_size(input->fixture.logFile->Path());
            input->rows = input->fixture.logFile->RecordCount();
            loglib_test::InitializeTimezoneData();
            input->configuration = declaredConfiguration ? DetectedConfiguration(input->fixture.logFile->Path())
                                                         : MakeTimestampConfiguration();
            return input;
        },
        [parseLoopOnly = options.parseLoopOnly](StreamingInput &input, benchmark::State &state, bool first) {
            const std::filesystem::path logPath = input.fixture.logFile->Path();
            if (first)
            {
                input.probe =
                    RunStreamingFlow(logPath, input.configuration, input.fixture.parser, /*captureMemory=*/true);
            }
            std::size_t rows = input.probe.rowCount;
            for (const auto _ : state)
            {
                const StreamingRunResult run = RunStreamingFlow(logPath, input.configuration, input.fixture.parser);
                rows = run.rowCount;
                if (parseLoopOnly)
                {
                    state.SetIterationTime(std::chrono::duration<double>(run.elapsed - run.appendTotal).count());
                }
            }
            if (rows != input.rows)
            {
                Fail(state, "parsed " + std::to_string(rows) + " rows, expected " + std::to_string(input.rows));
                return;
            }
            const auto iterations = static_cast<std::int64_t>(state.iterations());
            state.SetBytesProcessed(iterations * static_cast<std::int64_t>(input.bytes));
            state.SetItemsProcessed(iterations * static_cast<std::int64_t>(input.rows));

            constexpr double MIB = 1024.0 * 1024.0;
            const StreamingRunResult &probe = input.probe;
            const double appendMs = std::chrono::duration<double, std::milli>(probe.appendTotal).count();
            state.counters["AppendBatch_ms"] = appendMs;
            state.counters["row_memory_MiB"] = static_cast<double>(probe.memory.Total()) / MIB;
            state.counters["row_memory_B_per_row"] = probe.memory.BytesPerRow();
            state.counters["row_memory_to_file_ratio"] =
                input.bytes == 0 ? 0.0 : static_cast<double>(probe.memory.Total()) / static_cast<double>(input.bytes);
            state.counters["peak_ws_delta_MiB"] = static_cast<double>(probe.peakWorkingSetDeltaBytes) / MIB;
            state.counters["peak_ws_MiB"] = static_cast<double>(probe.peakWorkingSetBytes) / MIB;
        },
        LargeOptions{.iterations = options.iterations, .manualTime = options.parseLoopOnly}
    );
}

void RegisterLoadFile(
    const std::string &name,
    const Tier &tier,
    std::function<std::unique_ptr<loglib_test::GeneratedLogFile>()> makeFile,
    LoadFileOptions options
)
{
    struct LoadInput
    {
        std::unique_ptr<loglib_test::GeneratedLogFile> file;
        std::optional<loglib::LogConfiguration> configuration;
        std::size_t bytes = 0;
    };
    RegisterLarge<LoadInput>(
        name,
        tier,
        [makeFile = std::move(makeFile), declaredConfiguration = options.declaredConfiguration] {
            auto input = std::make_unique<LoadInput>();
            input->file = makeFile();
            input->bytes = std::filesystem::file_size(input->file->Path());
            loglib_test::InitializeTimezoneData();
            if (declaredConfiguration)
            {
                input->configuration = *DetectedConfiguration(input->file->Path());
            }
            return input;
        },
        [](LoadInput &input, benchmark::State &state, bool) {
            const std::filesystem::path path = input.file->Path();
            const auto load = [&] {
                loglib::LoadOptions loadOptions;
                loadOptions.configuration = input.configuration;
                return loglib::LoadFile(path, std::move(loadOptions));
            };
            std::size_t rows = 0;
            std::size_t errors = 0;
            for (const auto _ : state)
            {
                const loglib::LoadResult loaded = load();
                rows = loaded.table.RowCount();
                errors = loaded.errors.size();
            }
            if (rows != input.file->RecordCount() || errors != 0)
            {
                Fail(state, "loaded " + std::to_string(rows) + " rows and " + std::to_string(errors) + " errors");
                return;
            }
            const auto iterationCount = static_cast<std::int64_t>(state.iterations());
            state.SetBytesProcessed(iterationCount * static_cast<std::int64_t>(input.bytes));
            state.SetItemsProcessed(iterationCount * static_cast<std::int64_t>(rows));
        },
        LargeOptions{.iterations = options.iterations}
    );
}

} // namespace bench
