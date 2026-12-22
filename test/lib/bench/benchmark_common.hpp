/**
 * @brief Shared helpers of the library benchmarks: how a benchmark is registered and timed, and the fixtures they
 * share.
 *
 * Every library benchmark runs on Google Benchmark through the helpers here, so all of them follow the same rules.
 * Every Register function takes the name, the tier and an options struct, in that order. The tier says how often the
 * benchmark repeats and adds the smoke suffix to the name, so no caller passes a repetition count. RegisterLarge is for
 * an operation of about 50 ms or more: a fixed number of iterations per repetition, an untimed warm-up and an input
 * built once outside the timed part. RegisterSmall is for a shorter operation, which Google Benchmark repeats until a
 * minimum time has passed. Fail marks a wrong result, which makes the benchmark executable exit non-zero.
 *
 * RegisterStreaming builds on RegisterLarge for the end-to-end parse benchmarks: it parses a generated file into a
 * LogTable with any parser and reports throughput and memory counters. RegisterLoadFile does the same through LoadFile,
 * the path the application and slp use. The fixed seeds and timestamps make every run parse the same bytes.
 * CONTRIBUTING.md, section Benchmarking, says how to run and compare the benchmarks.
 */
#pragma once

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib_test/row_memory.hpp>
#include <loglib_test/sources.hpp>

#include <benchmark/benchmark.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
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
 * @brief Timed iterations per repetition of a large benchmark whose operation takes about 150 ms or less, and of one
 * that takes up to about 500 ms. More work per repetition averages out the noise of a shared machine. A benchmark of
 * about a second or more runs one iteration.
 */
inline constexpr int FAST_LARGE_ITERATIONS = 5;
inline constexpr int MEDIUM_LARGE_ITERATIONS = 3;

/**
 * @brief How big a benchmark is and how often it repeats. The full tier is the one whose figures are compared between
 * builds. The smoke tier registers the same benchmarks again at a smaller size and with fewer repetitions, to check
 * that they work and to give rough figures. Its names end in " (smoke)" so the two never mix in a comparison.
 */
struct Tier
{
    std::size_t rows = 0;
    bool smoke = false;
    int largeRepetitions = LARGE_REPETITIONS;
    int smallRepetitions = SMALL_REPETITIONS;
    double smallMinTimeSeconds = SMALL_MIN_TIME_SECONDS;
};

inline constexpr Tier FULL_TIER{.rows = 1'000'000};
inline constexpr Tier SMOKE_TIER{
    .rows = 50'000,
    .smoke = true,
    .largeRepetitions = 3,
    .smallRepetitions = 3,
    .smallMinTimeSeconds = 0.1,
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
 * @brief The name a benchmark gets in a tier: unchanged in the full tier, with " (smoke)" added in the smoke tier. The
 * Register functions apply it, so a caller passes the base name.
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
 * @brief How a large benchmark is timed.
 *
 * The default is one iteration per repetition, timed by the clock, in milliseconds. An operation that takes less than
 * about a second sets iterations to FAST_LARGE_ITERATIONS or MEDIUM_LARGE_ITERATIONS. A benchmark that measures an
 * interval itself sets manualTime and calls SetIterationTime in every iteration.
 */
struct LargeOptions
{
    int iterations = 1;
    bool manualTime = false;
    benchmark::TimeUnit unit = benchmark::kMillisecond;
};

/**
 * @brief Registers a benchmark for an operation of about 50 ms or more.
 *
 * The tier gives the repetitions and adds the smoke suffix to the name. The first call of body gets true as its last
 * argument; it is the warm-up, so it runs the operation once untimed before the timed loop. setup builds the input on
 * the first call, outside the timed part, and the input is freed after the last repetition.
 */
template <typename Input>
void RegisterLarge(
    const std::string &name,
    const Tier &tier,
    std::function<std::unique_ptr<Input>()> setup,
    std::function<void(Input &, benchmark::State &, bool)> body,
    LargeOptions options = {}
)
{
    struct Slot
    {
        std::function<std::unique_ptr<Input>()> setup;
        std::unique_ptr<Input> input;
        int calls = 0;
    };
    const auto slot = std::make_shared<Slot>();
    slot->setup = std::move(setup);
    const int repetitions = tier.largeRepetitions;
    benchmark::Benchmark *registered = benchmark::RegisterBenchmark(
        TierName(name, tier), [slot, body = std::move(body), repetitions](benchmark::State &state) {
            if (!slot->input)
            {
                slot->input = slot->setup();
            }
            const bool first = slot->calls == 0;
            body(*slot->input, state, first);
            if (++slot->calls >= repetitions)
            {
                slot->input.reset();
            }
        }
    );
    registered->Unit(options.unit)
        ->Iterations(options.iterations)
        ->Repetitions(repetitions)
        ->ReportAggregatesOnly(true);
    if (options.manualTime)
    {
        registered->UseManualTime();
    }
    else
    {
        registered->UseRealTime();
    }
}

/**
 * @brief Builds an input on first use and keeps it for the rest of the process. Small benchmarks share one with it.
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
 * @brief Process peak working set (Windows) or max RSS (POSIX), in bytes. An OS-level cross-check against RowMemory;
 * noisier across runs.
 */
std::size_t SamplePeakWorkingSetBytes();

/**
 * @brief Sink mirroring LogModel::OnBatch: forwards every batch to LogTable::AppendBatch, the loop the GUI thread runs.
 */
struct StreamSink : loglib::ParseSink
{
    loglib::LogTable *table = nullptr;
    std::chrono::steady_clock::duration appendTotal{};
    std::size_t appendBatches = 0;
    std::size_t appendLines = 0;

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
 * @brief Parser-agnostic streaming entry point: matches the static Parse overload shared by every parser, so
 * benchmarks can plug in the parse functions of each format.
 */
using ParserStreamFn =
    std::function<void(loglib::FileLineSource &, loglib::ParseSink &, const loglib::ParserOptions &)>;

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
    /**
     * @brief Populated only when captureMemory is set. Sampled while the LogTable is still alive so the counters
     * reflect steady state.
     */
    bool memoryCaptured = false;
    loglib_test::RowMemory memory;
    std::size_t peakWorkingSetBytes = 0;
    std::size_t peakWorkingSetDeltaBytes = 0;
};

StreamingRunResult RunStreamingFlow(
    const std::filesystem::path &logPath,
    const std::shared_ptr<const loglib::LogConfiguration> &configuration,
    const ParserStreamFn &parserStream,
    bool captureMemory = false
);

/**
 * @brief Loads a file without a configuration and returns the configuration that detection made for it. A benchmark
 * that uses it as the declared configuration parses the same file with every column and type named up front.
 */
std::shared_ptr<const loglib::LogConfiguration> DetectedConfiguration(const std::filesystem::path &path);

/**
 * @brief The input of one streaming benchmark: the log file to parse and the parser that reads it.
 */
struct StreamingFixture
{
    std::unique_ptr<loglib_test::GeneratedLogFile> logFile;
    ParserStreamFn parser;
    /**
     * @brief Anything that must stay alive while the benchmark runs, such as a registered extra template.
     */
    std::shared_ptr<void> keepAlive;
};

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
};

/**
 * @brief Registers an end-to-end streaming benchmark.
 *
 * The first call parses once untimed to capture the memory counters: the AppendBatch wall time, the row memory of the
 * table (row_memory_MiB, row_memory_B_per_row, row_memory_to_file_ratio) and the peak working set. The timed
 * repetitions follow, and each checks the row count after the timed part.
 */
void RegisterStreaming(
    const std::string &name,
    const Tier &tier,
    std::function<StreamingFixture()> makeFixture,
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
void RegisterLoadFile(
    const std::string &name,
    const Tier &tier,
    std::function<std::unique_ptr<loglib_test::GeneratedLogFile>()> makeFile,
    LoadFileOptions options = {}
);

} // namespace bench
