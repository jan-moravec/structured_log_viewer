// JSON parser benchmarks for loglib. See CONTRIBUTING.md ## Benchmarking for the PR-process docs (regression
// gate, how to read the figures, how to run). The benchmark executable refuses to run in a Debug build.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/sources.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
#include <test_common/log_record.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace loglib_test;
using test_common::GenerateRandomLogRecords;
using test_common::GenerateWideLogRecords;

namespace bench
{

namespace
{

/**
 * Records with nested objects, in the shapes of a slog call site, an HTTP middleware and an ECS logger. They flatten
 * into twelve columns: three top-level fields and nine leaves at depths of two to four.
 */
std::vector<test_common::LogRecord> GenerateNestedLogRecords(std::size_t count)
{
    static constexpr std::array<const char *, 4> FILES = {"main.go", "server.go", "store.go", "router.go"};
    static constexpr std::array<const char *, 4> FUNCTIONS = {"main.run", "server.handle", "store.get", "router.match"};
    static constexpr std::array<const char *, 4> METHODS = {"GET", "POST", "PUT", "DELETE"};
    static constexpr std::array<int, 4> STATUSES = {200, 204, 404, 500};

    std::vector<test_common::LogRecord> records =
        GenerateRandomLogRecords(count, WIDE_FIXTURE_SEED, DeterministicBenchmarkTimestamps());
    // NOLINTNEXTLINE(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed)
    std::mt19937 rng(WIDE_FIXTURE_SEED);
    const auto pick = [&rng] { return static_cast<std::size_t>(rng() % 4); };
    for (test_common::LogRecord &record : records)
    {
        test_common::LogRecord nested = glz::generic_sorted_u64{};
        nested["timestamp"] = record["timestamp"];
        nested["level"] = record["level"];
        nested["message"] = record["message"];
        nested["source"]["file"] = std::string(FILES[pick()]);
        nested["source"]["line"] = static_cast<std::int64_t>(rng() % 2000);
        nested["source"]["function"] = std::string(FUNCTIONS[pick()]);
        nested["http"]["request"]["method"] = std::string(METHODS[pick()]);
        nested["http"]["request"]["path"] = "/api/items/" + std::to_string(rng() % 100'000);
        nested["http"]["response"]["status"] = static_cast<std::int64_t>(STATUSES[pick()]);
        nested["log"]["origin"]["file"]["name"] = std::string(FILES[pick()]);
        nested["log"]["origin"]["file"]["line"] = static_cast<std::int64_t>(rng() % 2000);
        nested["log"]["origin"]["function"] = std::string(FUNCTIONS[pick()]);
        record = std::move(nested);
    }
    return records;
}

/**
 * JSON Lines with one broken line after every hundredth record. The record count stays the same, and each broken
 * line must give one error and leave the lines around it intact.
 */
test_common::LogFormat JsonLinesWithBrokenLines()
{
    auto base = test_common::JsonLines();
    const auto counter = std::make_shared<std::size_t>(0);
    return test_common::LogFormat{
        .suggestedExtension = base.suggestedExtension,
        .writeHeader = base.writeHeader,
        .writeLine = [base = std::move(base), counter](const test_common::LogRecord &record) {
            std::string out = base.writeLine(record);
            if (++*counter % 100 == 0)
            {
                out += "\n{\"timestamp\": \"broken";
            }
            return out;
        },
    };
}

} // namespace

void RegisterJsonBenchmarks()
{
    // Large-file streaming benchmark (1'000'000 lines, ~170 MB). End-to-end GUI flow: LogTable::AddSource plus
    // a sink that calls LogTable::AppendBatch per OnBatch, with a Type::Time column so the streaming parser
    // does real inline timestamp promotion. Pinned seed and timestamps keep the record bytes identical across runs
    // and to the logfmt benchmark.
    // It is registered a second time at the smoke size.
    for (const Tier &tier : BOTH_TIERS)
    {
        RegisterStreaming(
            "Stream " + CountText(tier.rows) + " JSON log entries to LogTable",
            tier,
            LargeLogFile(LogFileFormat::Json, tier.rows),
            JsonSpec()
        );
    }

    // The log of a web service (500'000 lines, ~200 MB): fifteen fields, five of which have few values and become
    // enumerations, and a nested object. LoadFile gets no configuration, so it detects the time column. The thread
    // counts show how the load scales; AppendBatch_ms is the part that only one thread can do.
    constexpr Tier SERVICE_TIER{.rows = 500'000, .suffix = ""};
    for (const Tier &tier : {SERVICE_TIER, SMOKE_TIER})
    {
        RegisterLoadFile(
            "LoadFile on " + CountText(tier.rows) + " service log entries", tier, ServiceLogFile(tier.rows)
        );
    }
    for (const unsigned int threads : {1U, 8U, 16U})
    {
        RegisterStreaming(
            "Stream " + CountText(SERVICE_TIER.rows) + " service log entries to LogTable, " + std::to_string(threads) +
                (threads == 1 ? " thread" : " threads"),
            SERVICE_TIER,
            ServiceLogFile(SERVICE_TIER.rows),
            JsonSpec(),
            StreamingOptions{.iterations = threads == 1 ? 1 : FAST_LARGE_ITERATIONS, .threads = threads}
        );
    }

    // Wide-row streaming benchmark (200'000 lines, ~30 fields per line). Stresses the per-line field-iteration cost
    // (InsertSorted, ExtractFieldKey, ParseLine, IsKeyInAnyColumn). The line count is lower than the large
    // one so total field operations stay comparable.
    RegisterStreaming(
        "Stream 200'000 wide JSON log entries to LogTable",
        FULL_TIER,
        MakeLazy<GeneratedLogFile>([] {
            return std::make_unique<GeneratedLogFile>(
                "test.jsonl",
                GenerateWideLogRecords(
                    200'000, /*columnCount=*/30, WIDE_FIXTURE_SEED, DeterministicBenchmarkTimestamps()
                ),
                test_common::JsonLines()
            );
        }),
        JsonSpec(),
        StreamingOptions{.iterations = FAST_LARGE_ITERATIONS}
    );

    // Nested-object streaming benchmark, the size of the wide one. It measures what flattening objects into dotted
    // keys costs: the path building and the recursion, on top of the per-leaf work.
    RegisterStreaming(
        "Stream 200'000 nested JSON log entries to LogTable",
        FULL_TIER,
        MakeLazy<GeneratedLogFile>([] {
            return std::make_unique<GeneratedLogFile>(
                "test.jsonl", GenerateNestedLogRecords(200'000), test_common::JsonLines()
            );
        }),
        JsonSpec(),
        StreamingOptions{.iterations = FAST_LARGE_ITERATIONS}
    );

    RegisterStreaming(
        "Stream 1'000'000 JSON log entries with a broken line every 100 lines to LogTable",
        FULL_TIER,
        MakeLazy<GeneratedLogFile>([] { return MakeLogFile(FULL_TIER.rows, JsonLinesWithBrokenLines()); }),
        JsonSpec(),
        StreamingOptions{.expectedErrors = FULL_TIER.rows / 100}
    );
}

} // namespace bench
