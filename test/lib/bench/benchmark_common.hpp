/**
 * @brief Shared helpers of the library benchmarks: how a benchmark is registered and timed, and the fixtures they
 * share.
 *
 * Every library benchmark runs on Google Benchmark through the helpers here, so all of them follow the same rules.
 * Every Register function takes the name, the tier and then what to run. The tier says how often the benchmark repeats
 * and adds the smoke suffix to the name, so no caller passes a repetition count. RegisterLarge is for an operation of
 * about 50 ms or more: the benchmark says what it runs once and how to check the result, and the harness does the
 * warm-up, the loop, the clock and the failure. RegisterSmall is for a shorter operation, which Google Benchmark
 * repeats until a minimum time has passed. Fail marks a wrong result, which makes the benchmark executable exit
 * non-zero.
 *
 * LargeLogFile gives the generated files that several benchmarks read, each written once per process. RegisterStreaming
 * builds on RegisterLarge for the end-to-end parse benchmarks: it parses a file into a LogTable and reports throughput
 * and memory counters. RegisterLoadFile does the same through LoadFile, the path the application and slp use. The fixed
 * seeds and timestamps make every run parse the same bytes. CONTRIBUTING.md, section Benchmarking, says how to run and
 * compare the benchmarks.
 */
#pragma once

#include <loglib/config/format_spec.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib_test/row_memory.hpp>
#include <loglib_test/sources.hpp>

#include <test_common/log_format.hpp>

#include <benchmark/benchmark.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace bench
{

/**
 * @brief Repetitions of a large benchmark. Each repetition is one timed iteration.
 */
inline constexpr int LARGE_REPETITIONS = 5;

/**
 * @brief Repetitions of a small benchmark. Each repetition runs for at least SMALL_MIN_TIME_SECONDS.
 */
inline constexpr int SMALL_REPETITIONS = 5;

/**
 * @brief Minimum time of one repetition of a small benchmark.
 */
inline constexpr double SMALL_MIN_TIME_SECONDS = 0.3;

/**
 * @brief Timed iterations per repetition of a large benchmark whose operation takes about 150 ms or less.
 *
 * More work per repetition averages out the noise of a shared machine. A benchmark of about a second or more runs one
 * iteration.
 */
inline constexpr int FAST_LARGE_ITERATIONS = 5;

/**
 * @brief Timed iterations per repetition of a large benchmark whose operation takes up to about 500 ms.
 */
inline constexpr int MEDIUM_LARGE_ITERATIONS = 3;

/**
 * @brief How big a benchmark is and how often it repeats. The full tier is the one whose figures are compared between
 * builds. The smoke tier registers the same benchmarks again at a smaller size and with fewer repetitions, to check
 * that they work and to give rough figures. The gigabyte tier loads a file of about 1 GB and works with it, and runs
 * only when asked for. The suffix is added to the names of a tier, so the tiers never mix in a comparison.
 */
struct Tier
{
    std::size_t rows = 0;
    std::string_view suffix;
    int largeRepetitions = LARGE_REPETITIONS;
    int smallRepetitions = SMALL_REPETITIONS;
    double smallMinTimeSeconds = SMALL_MIN_TIME_SECONDS;
};

inline constexpr Tier FULL_TIER{.rows = 1'000'000, .suffix = ""};
inline constexpr Tier SMOKE_TIER{
    .rows = 50'000,
    .suffix = " (smoke)",
    .largeRepetitions = 3,
    .smallRepetitions = 3,
    .smallMinTimeSeconds = 0.1,
};

/**
 * @brief Its rows are service log lines of about 400 bytes.
 */
inline constexpr Tier GIGABYTE_TIER{
    .rows = 2'500'000,
    .suffix = " (1 GB)",
    .largeRepetitions = 3,
    .smallRepetitions = 3,
};

/**
 * @brief The full tier and the smoke tier, for a benchmark that runs in both.
 */
inline constexpr std::array<Tier, 2> BOTH_TIERS{FULL_TIER, SMOKE_TIER};

/**
 * @brief A count with a quote between groups of three digits, as the benchmark names write it: 1'000'000.
 */
std::string CountText(std::size_t count);

/**
 * @brief The name a benchmark gets in a tier, with the suffix of the tier. The Register functions apply it, so a caller
 * passes the base name.
 */
std::string TierName(const std::string &name, const Tier &tier);

/**
 * @brief Marks the benchmark as failed. Google Benchmark drops a skipped run from its output, so the flag is what makes
 * the executable exit non-zero.
 */
void Fail(benchmark::State &state, const std::string &message);

/**
 * @brief True when any benchmark reported a wrong result.
 */
bool AnyFailure();

/**
 * @brief Builds an input on first use and keeps it until it is destroyed. Benchmarks that share an input hold the same
 * one.
 */
template <typename Input> class LazyInput
{
public:
    explicit LazyInput(std::function<std::unique_ptr<Input>()> make)
        : mMake(std::move(make))
    {
    }

    Input &Get()
    {
        if (!mValue)
        {
            mValue = mMake();
        }
        return *mValue;
    }

private:
    std::function<std::unique_ptr<Input>()> mMake;
    std::unique_ptr<Input> mValue;
};

template <typename Input> std::shared_ptr<LazyInput<Input>> MakeLazy(std::function<std::unique_ptr<Input>()> make)
{
    return std::make_shared<LazyInput<Input>>(std::move(make));
}

/**
 * @brief The input of a benchmark that needs none.
 */
struct NoInput
{
};

/**
 * @brief The LazyInput of a benchmark that needs no input.
 */
std::shared_ptr<LazyInput<NoInput>> NoInputs();

/**
 * @brief Reports the throughput of a benchmark that did the given work in every iteration. No bytes means that the
 * benchmark has no byte rate.
 */
void SetThroughput(benchmark::State &state, std::size_t itemsPerRun, std::size_t bytesPerRun = 0);

/**
 * @brief One large benchmark: its input, the operation it times and the check of the result.
 *
 * run does the whole operation once. What it destroys before it returns is part of the time. It throws when the
 * operation went wrong, which fails the benchmark. report checks the last result outside the timed part and sets the
 * throughput and the counters. When seconds is set, it gives the time of an iteration from the result instead of the
 * clock. When prepare is set, it runs before every run and is not timed. None of them may capture the input: it is
 * given to them, so that it can be freed after the last benchmark that reads it.
 */
template <typename Input, typename Result> struct LargeBenchmark
{
    std::shared_ptr<LazyInput<Input>> input;
    std::function<Result(Input &)> run;
    std::function<void(benchmark::State &, Input &, const Result &)> report;
    std::function<double(const Result &)> seconds = {};
    std::function<void(Input &)> prepare = {};
    /**
     * @brief An operation that takes less than about a second uses FAST_LARGE_ITERATIONS or MEDIUM_LARGE_ITERATIONS.
     */
    int iterations = 1;
    /**
     * @brief Untimed runs before the first repetition.
     */
    int warmUpRuns = 1;
    benchmark::TimeUnit unit = benchmark::kMillisecond;
};

/**
 * @brief Registers a benchmark for an operation of about 50 ms or more.
 *
 * The tier gives the repetitions and adds the smoke suffix to the name. The input is built on the first call, outside
 * the timed part, and released after the last repetition.
 */
template <typename Input, typename Result>
void RegisterLarge(const std::string &name, const Tier &tier, LargeBenchmark<Input, Result> spec)
{
    struct Slot
    {
        LargeBenchmark<Input, Result> spec;
        int calls = 0;
    };
    const int repetitions = tier.largeRepetitions;
    const int iterations = spec.iterations;
    const benchmark::TimeUnit unit = spec.unit;
    const bool manualTime = static_cast<bool>(spec.seconds);
    const auto slot = std::make_shared<Slot>(Slot{.spec = std::move(spec)});

    benchmark::Benchmark *registered =
        benchmark::RegisterBenchmark(TierName(name, tier), [slot, repetitions](benchmark::State &state) {
            // Outside the try block: a benchmark whose input cannot be built ends the whole run.
            Input &input = slot->spec.input->Get();
            try
            {
                if (slot->calls == 0)
                {
                    for (int i = 0; i < slot->spec.warmUpRuns; ++i)
                    {
                        if (slot->spec.prepare)
                        {
                            slot->spec.prepare(input);
                        }
                        static_cast<void>(slot->spec.run(input));
                    }
                }
                std::optional<Result> result;
                for (const auto _ : state)
                {
                    if (slot->spec.prepare)
                    {
                        state.PauseTiming();
                        slot->spec.prepare(input);
                        state.ResumeTiming();
                    }
                    result = slot->spec.run(input);
                    if (slot->spec.seconds)
                    {
                        state.SetIterationTime(slot->spec.seconds(*result));
                    }
                }
                slot->spec.report(state, input, *result);
            }
            catch (const std::exception &e)
            {
                Fail(state, e.what());
            }
            if (++slot->calls >= repetitions)
            {
                slot->spec.input.reset();
            }
        });
    registered->Unit(unit)->Iterations(iterations)->Repetitions(repetitions)->ReportAggregatesOnly(true);
    if (manualTime)
    {
        registered->UseManualTime();
    }
    else
    {
        registered->UseRealTime();
    }
}

/**
 * @brief A generated log file that several benchmarks read. It is written on first use and removed after the last.
 */
using SharedLogFile = std::shared_ptr<LazyInput<loglib_test::GeneratedLogFile>>;

/**
 * @brief The formats that more than one benchmark reads.
 */
enum class LogFileFormat : std::uint8_t
{
    Json,
    Logfmt,
    Csv,
    ApacheCombined,
};

/**
 * @brief The file of rows records in a format, with the pinned seed and timestamps. Equal arguments give one file.
 */
SharedLogFile LargeLogFile(LogFileFormat format, std::size_t rows);

/**
 * @brief The service log of that many lines, which has the fields of a real log. Equal arguments give one file.
 */
SharedLogFile ServiceLogFile(std::size_t rows);

/**
 * @brief Writes a file like LargeLogFile does, in any format, for a benchmark that has a file of its own.
 */
std::unique_ptr<loglib_test::GeneratedLogFile> MakeLogFile(
    std::size_t rows, const test_common::LogFormat &format, const test_common::RecordSchema &schema = {}
);

/**
 * @brief Registers a benchmark for an operation under about 50 ms. The tier gives the repetitions and the minimum time
 * of one repetition. fn builds nothing itself: capture the prepared input.
 */
void RegisterSmall(
    const std::string &name,
    const Tier &tier,
    std::function<void(benchmark::State &)> fn,
    benchmark::TimeUnit unit = benchmark::kMillisecond
);

/**
 * @brief Sink mirroring LogModel::OnBatch: forwards every batch to LogTable::AppendBatch, the loop the GUI thread runs.
 */
struct StreamSink : loglib::ParseSink
{
    loglib::LogTable *table = nullptr;
    std::chrono::steady_clock::duration appendTotal{};
    std::size_t appendBatches = 0;
    std::size_t appendLines = 0;
    std::size_t errorCount = 0;

    loglib::KeyIndex &Keys() override;
    void OnBatch(loglib::RowBatch batch) override;
    void OnFinished(bool cancelled) override;
};

/**
 * @brief LogConfiguration with one Type::Time column for timestamp, so the parser does real inline timestamp promotion
 * (the GUI's typical shape).
 */
std::shared_ptr<const loglib::LogConfiguration> MakeTimestampConfiguration();

/**
 * @brief Results of one end-to-end streaming run. The timed window covers LogTable construction, mmap, Parse and
 * ~LogTable. Sink stats and row count are copied out before the inner scope closes so the caller can inspect them after
 * the timer stops.
 */
struct StreamingRunResult
{
    std::chrono::steady_clock::duration elapsed{};
    std::chrono::steady_clock::duration appendTotal{};
    std::size_t appendBatches = 0;
    std::size_t appendLines = 0;
    std::size_t rowCount = 0;
    std::size_t errorCount = 0;
    /**
     * @brief Populated only when captureMemory is set. Sampled while the LogTable is still alive so the counters
     * reflect steady state.
     */
    loglib_test::RowMemory memory;
};

StreamingRunResult RunStreamingFlow(
    const std::filesystem::path &logPath,
    const std::shared_ptr<const loglib::LogConfiguration> &configuration,
    const loglib::FormatSpec &format,
    bool captureMemory = false,
    unsigned int threads = 0
);

/**
 * @brief Loads a file without a configuration and returns the configuration that detection made for it. A benchmark
 * that uses it as the declared configuration parses the same file with every column and type named up front.
 */
std::shared_ptr<const loglib::LogConfiguration> DetectedConfiguration(const std::filesystem::path &path);

/**
 * @brief How an end-to-end streaming benchmark runs.
 */
struct StreamingOptions
{
    /**
     * @brief Leave the time the sink spends in LogTable::AppendBatch out of the figure.
     */
    bool parseLoopOnly = false;
    int iterations = MEDIUM_LARGE_ITERATIONS;
    /**
     * @brief Start the table with the configuration that detection makes for the file, so every column is declared.
     */
    bool declaredConfiguration = false;
    /**
     * @brief The parse errors the file must give.
     */
    std::size_t expectedErrors = 0;
    /**
     * @brief The worker threads of the parse. Zero means the default of the library.
     */
    unsigned int threads = 0;
};

/**
 * @brief Registers an end-to-end streaming benchmark.
 *
 * The setup of the input parses once untimed to capture the memory counters: the AppendBatch wall time and the row
 * memory of the table (row_memory_MiB, row_memory_B_per_row, row_memory_to_file_ratio). The timed repetitions follow,
 * and each checks the row count and the error count after the timed part.
 */
void RegisterStreaming(
    const std::string &name,
    const Tier &tier,
    SharedLogFile file,
    const loglib::FormatSpec &format,
    StreamingOptions options = {}
);

/**
 * @brief How a LoadFile benchmark runs.
 */
struct LoadFileOptions
{
    /**
     * @brief Start the table with the configuration that detection makes for the file.
     */
    bool declaredConfiguration = false;
    int iterations = FAST_LARGE_ITERATIONS;
};

/**
 * @brief Registers a benchmark of LoadFile on a generated file, the path the application and slp use. The check is the
 * row count; the load must report no errors.
 */
void RegisterLoadFile(const std::string &name, const Tier &tier, SharedLogFile file, LoadFileOptions options = {});

} // namespace bench
