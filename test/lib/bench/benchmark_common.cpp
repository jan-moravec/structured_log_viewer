// Definitions of the shared benchmark helpers declared in benchmark_common.hpp.

#include "benchmark_common.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/row_memory.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>
#include <loglib_test/time_zones.hpp>

#include <test_common/log_generator.hpp>
#include <test_common/service_log.hpp>

#include <benchmark/benchmark.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>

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
    SharedLogFile file;
    std::filesystem::path path;
    std::shared_ptr<const loglib::LogConfiguration> configuration;
    std::size_t bytes = 0;
    std::size_t rows = 0;
    StreamingRunResult probe;
};

struct LoadInput
{
    SharedLogFile file;
    std::optional<loglib::LogConfiguration> configuration;
    std::size_t bytes = 0;
};

struct LoadCounts
{
    std::size_t rows = 0;
    std::size_t errors = 0;
};

/**
 * The CSV schema, derived from the first record of a generator seeded like the real run, so it matches what the file
 * will hold without materializing the records.
 */
test_common::RecordSchema SampleStreamingSchema(std::uint32_t seed, const test_common::TimestampPolicy &timestamps)
{
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed)
    std::mt19937 rng(seed);
    const test_common::LogRecord probe = test_common::GenerateRandomLogRecord(rng, 0, timestamps);
    return test_common::DeriveSchemaFromRecord(probe);
}

std::unique_ptr<loglib_test::GeneratedLogFile> MakeLargeFile(LogFileFormat format, std::size_t rows)
{
    switch (format)
    {
    case LogFileFormat::Json:
        return MakeLogFile(rows, test_common::JsonLines());
    case LogFileFormat::Logfmt:
        return MakeLogFile(rows, test_common::Logfmt());
    case LogFileFormat::Csv:
    {
        const test_common::RecordSchema schema =
            SampleStreamingSchema(loglib_test::LARGE_FIXTURE_SEED, loglib_test::DeterministicBenchmarkTimestamps());
        return MakeLogFile(rows, test_common::Csv(schema), schema);
    }
    case LogFileFormat::ApacheCombined:
        break;
    }
    return MakeLogFile(rows, test_common::ApacheCombinedFormat());
}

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
    return std::string(name).append(tier.suffix);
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

std::shared_ptr<LazyInput<NoInput>> NoInputs()
{
    return MakeLazy<NoInput>([] { return std::make_unique<NoInput>(); });
}

void SetThroughput(benchmark::State &state, std::size_t itemsPerRun, std::size_t bytesPerRun)
{
    const auto iterations = static_cast<std::int64_t>(state.iterations());
    state.SetItemsProcessed(iterations * static_cast<std::int64_t>(itemsPerRun));
    if (bytesPerRun != 0)
    {
        state.SetBytesProcessed(iterations * static_cast<std::int64_t>(bytesPerRun));
    }
}

std::unique_ptr<loglib_test::GeneratedLogFile> MakeLogFile(
    std::size_t rows, const test_common::LogFormat &format, const test_common::RecordSchema &schema
)
{
    return std::make_unique<loglib_test::GeneratedLogFile>(
        std::string("bench").append(format.suggestedExtension),
        loglib_test::StreamedRecords{
            .count = rows,
            .seed = loglib_test::LARGE_FIXTURE_SEED,
            .timestamps = loglib_test::DeterministicBenchmarkTimestamps(),
        },
        format,
        schema
    );
}

SharedLogFile LargeLogFile(LogFileFormat format, std::size_t rows)
{
    // Weak, so a file lives as long as a registered benchmark still needs it. Everything registers before anything
    // runs, so all the readers of a file hold it from the start.
    static std::map<std::pair<LogFileFormat, std::size_t>, std::weak_ptr<LazyInput<loglib_test::GeneratedLogFile>>>
        files;
    auto &entry = files[{format, rows}];
    SharedLogFile file = entry.lock();
    if (!file)
    {
        file = MakeLazy<loglib_test::GeneratedLogFile>([format, rows] { return MakeLargeFile(format, rows); });
        entry = file;
    }
    return file;
}

SharedLogFile ServiceLogFile(std::size_t rows)
{
    // Weak for the same reason as in LargeLogFile.
    static std::map<std::size_t, std::weak_ptr<LazyInput<loglib_test::GeneratedLogFile>>> files;
    auto &entry = files[rows];
    SharedLogFile file = entry.lock();
    if (!file)
    {
        file = MakeLazy<loglib_test::GeneratedLogFile>([rows] {
            return std::make_unique<loglib_test::GeneratedLogFile>(
                "service.jsonl", rows, [rows](const std::filesystem::path &path) {
                    test_common::WriteServiceLog(path, rows);
                }
            );
        });
        entry = file;
    }
    return file;
}

loglib::KeyIndex &StreamSink::Keys()
{
    return table->Keys();
}

void StreamSink::OnBatch(loglib::RowBatch batch)
{
    const std::size_t lines = batch.lines.size();
    const auto start = std::chrono::steady_clock::now();
    {
        const loglib::LogTable::AppendBatchResult report = table->AppendBatch(std::move(batch));
        errorCount += report.errors.size();
    }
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
    const loglib::FormatSpec &format,
    bool captureMemory,
    unsigned int threads
)
{
    StreamingRunResult result;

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
        opts.threads = threads;
        opts.sourceTime.zone = table.TimeSettings().sourceTime.zone;

        loglib::ParseFile(*parseSource, format, sink, opts);

        result.appendTotal = sink.appendTotal;
        result.appendBatches = sink.appendBatches;
        result.appendLines = sink.appendLines;
        result.rowCount = table.RowCount();
        result.errorCount = sink.errorCount;

        if (captureMemory)
        {
            result.memory = loglib_test::MeasureRowMemory(table);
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
    const std::string &name,
    const Tier &tier,
    SharedLogFile file,
    const loglib::FormatSpec &format,
    StreamingOptions options
)
{
    LargeBenchmark<StreamingInput, StreamingRunResult> spec{
        .input = MakeLazy<StreamingInput>([file = std::move(file),
                                           format,
                                           declaredConfiguration = options.declaredConfiguration,
                                           threads = options.threads] {
            auto input = std::make_unique<StreamingInput>();
            input->file = file;
            const loglib_test::GeneratedLogFile &logFile = file->Get();
            input->path = logFile.Path();
            input->bytes = std::filesystem::file_size(input->path);
            input->rows = logFile.RecordCount();
            loglib_test::InitializeTimezoneData();
            input->configuration =
                declaredConfiguration ? DetectedConfiguration(input->path) : MakeTimestampConfiguration();
            input->probe = RunStreamingFlow(input->path, input->configuration, format, /*captureMemory=*/true, threads);
            return input;
        }),
        .run =
            [format, threads = options.threads](StreamingInput &input) {
                return RunStreamingFlow(input.path, input.configuration, format, /*captureMemory=*/false, threads);
            },
        .report =
            [expectedErrors = options.expectedErrors](
                benchmark::State &state, StreamingInput &input, const StreamingRunResult &run
            ) {
                if (run.rowCount != input.rows || run.errorCount != expectedErrors)
                {
                    Fail(
                        state,
                        "parsed " + std::to_string(run.rowCount) + " rows and " + std::to_string(run.errorCount) +
                            " errors, expected " + std::to_string(input.rows) + " and " + std::to_string(expectedErrors)
                    );
                    return;
                }
                SetThroughput(state, input.rows, input.bytes);

                constexpr double MIB = 1024.0 * 1024.0;
                const StreamingRunResult &probe = input.probe;
                state.counters["AppendBatch_ms"] = std::chrono::duration<double, std::milli>(probe.appendTotal).count();
                state.counters["row_memory_MiB"] = static_cast<double>(probe.memory.Total()) / MIB;
                state.counters["row_memory_B_per_row"] = probe.memory.BytesPerRow();
                state.counters["row_memory_to_file_ratio"] =
                    input.bytes == 0 ? 0.0
                                     : static_cast<double>(probe.memory.Total()) / static_cast<double>(input.bytes);
            },
        .iterations = options.iterations,
        .warmUpRuns = 0,
    };
    if (options.parseLoopOnly)
    {
        spec.seconds = [](const StreamingRunResult &run) {
            return std::chrono::duration<double>(run.elapsed - run.appendTotal).count();
        };
    }
    RegisterLarge(name, tier, std::move(spec));
}

void RegisterLoadFile(const std::string &name, const Tier &tier, SharedLogFile file, LoadFileOptions options)
{
    RegisterLarge(
        name,
        tier,
        LargeBenchmark<LoadInput, LoadCounts>{
            .input =
                MakeLazy<LoadInput>([file = std::move(file), declaredConfiguration = options.declaredConfiguration] {
                    auto input = std::make_unique<LoadInput>();
                    input->file = file;
                    const std::filesystem::path path = file->Get().Path();
                    input->bytes = std::filesystem::file_size(path);
                    loglib_test::InitializeTimezoneData();
                    if (declaredConfiguration)
                    {
                        input->configuration = *DetectedConfiguration(path);
                    }
                    return input;
                }),
            // The table is destroyed before the run returns, so its destruction is part of the time.
            .run =
                [](LoadInput &input) {
                    loglib::LoadOptions loadOptions;
                    loadOptions.configuration = input.configuration;
                    const loglib::LoadResult loaded =
                        loglib::LoadFile(input.file->Get().Path(), std::move(loadOptions));
                    return LoadCounts{.rows = loaded.table.RowCount(), .errors = loaded.errors.size()};
                },
            .report =
                [](benchmark::State &state, LoadInput &input, const LoadCounts &counts) {
                    if (counts.rows != input.file->Get().RecordCount() || counts.errors != 0)
                    {
                        Fail(
                            state,
                            "loaded " + std::to_string(counts.rows) + " rows and " + std::to_string(counts.errors) +
                                " errors"
                        );
                        return;
                    }
                    SetThroughput(state, counts.rows, input.bytes);
                },
            .iterations = options.iterations,
        }
    );
}

} // namespace bench
