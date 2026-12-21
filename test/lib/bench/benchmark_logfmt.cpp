// logfmt parser benchmarks. Mirror of the JSON large and wide streaming benchmarks through the shared
// benchmark_common.hpp harness; lines/s is directly comparable across formats (MB/s differs because logfmt has
// fewer bytes/line than JSON). See CONTRIBUTING.md ## Benchmarking.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/common.hpp>

#include <loglib/core/file_line_source.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>

#include <benchmark/benchmark.h>

#include <memory>

using namespace loglib;
using namespace loglib_test;
using test_common::GenerateWideLogRecords;

namespace bench
{

namespace
{

/**
 * ParseStream adapter for RegisterStreaming. Free function (rather than a ParserStreamFn
 * global) to avoid bugprone-throwing-static-initialization from std::function's ctor.
 */
void LogfmtStream(FileLineSource &source, ParseSink &sink, const ParserOptions &options)
{
    ParseFile(source, LogfmtSpec(), sink, options);
}

} // namespace

void RegisterLogfmtBenchmarks()
{
    // Large-file streaming benchmark (1'000'000 lines). Mirrors the JSON one. The streaming constructor avoids
    // materializing the 1M records, and the pinned seed and timestamps make the bytes match the JSON fixture.
    // It is registered a second time at the smoke size.
    for (const Tier &tier : {FULL_TIER, SMOKE_TIER})
    {
        RegisterStreaming(
            TierName("Stream " + CountText(tier.rows) + " logfmt log entries to LogTable", tier),
            [rows = tier.rows] {
                return StreamingFixture{
                    .logFile = std::make_unique<GeneratedLogFile>(
                        "test.logfmt",
                        StreamedRecords{
                            .count = rows,
                            .seed = LARGE_FIXTURE_SEED,
                            .timestamps = DeterministicBenchmarkTimestamps(),
                        },
                        test_common::Logfmt()
                    ),
                    .parser = LogfmtStream,
                };
            },
            /*parseLoopOnly=*/false,
            MEDIUM_LARGE_ITERATIONS,
            tier.largeRepetitions
        );
    }

    // The same rows through LoadFile with no configuration, as the application and slp load them, and through the
    // stream flow with every column declared up front.
    const auto makeFullFile = [] {
        return std::make_unique<GeneratedLogFile>(
            "test.logfmt",
            StreamedRecords{
                .count = FULL_TIER.rows,
                .seed = LARGE_FIXTURE_SEED,
                .timestamps = DeterministicBenchmarkTimestamps(),
            },
            test_common::Logfmt()
        );
    };
    RegisterLoadFile("LoadFile on 1'000'000 logfmt log entries", makeFullFile);
    RegisterStreaming(
        "Stream 1'000'000 logfmt log entries to LogTable (declared configuration)",
        [makeFullFile] { return StreamingFixture{.logFile = makeFullFile(), .parser = LogfmtStream}; },
        /*parseLoopOnly=*/false,
        MEDIUM_LARGE_ITERATIONS,
        LARGE_REPETITIONS,
        /*declaredConfiguration=*/true
    );

    // Wide-row streaming benchmark, mirror of the JSON one. Stresses the per-field hot loop in LogfmtLineDecoder.
    // Nested array/object fields land as quoted JSON strings in logfmt (see Logfmt()), while the JSON parser flattens
    // an object into one column per field and so has a column more. Treat cross-format lines/s as broadly comparable,
    // not exactly.
    RegisterStreaming(
        "Stream 200'000 wide logfmt log entries to LogTable",
        [] {
            return StreamingFixture{
                .logFile = std::make_unique<GeneratedLogFile>(
                    "test.logfmt",
                    GenerateWideLogRecords(
                        200'000, /*columnCount=*/30, WIDE_FIXTURE_SEED, DeterministicBenchmarkTimestamps()
                    ),
                    test_common::Logfmt()
                ),
                .parser = LogfmtStream,
            };
        },
        /*parseLoopOnly=*/false,
        FAST_LARGE_ITERATIONS
    );
}

} // namespace bench
