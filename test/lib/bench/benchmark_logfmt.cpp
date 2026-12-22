// logfmt parser benchmarks. Mirror of the JSON large and wide streaming benchmarks through the shared
// benchmark_common.hpp harness; lines/s is directly comparable across formats (MB/s differs because logfmt has
// fewer bytes/line than JSON). See CONTRIBUTING.md ## Benchmarking.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/sources.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>

#include <memory>

using namespace loglib_test;
using test_common::GenerateWideLogRecords;

namespace bench
{

void RegisterLogfmtBenchmarks()
{
    // Large-file streaming benchmark (1'000'000 lines). Mirrors the JSON one. The pinned seed and timestamps make the
    // records match the JSON fixture.
    // It is registered a second time at the smoke size.
    for (const Tier &tier : BOTH_TIERS)
    {
        RegisterStreaming(
            "Stream " + CountText(tier.rows) + " logfmt log entries to LogTable",
            tier,
            LargeLogFile(LogFileFormat::Logfmt, tier.rows),
            LogfmtSpec()
        );
    }

    // The same rows through LoadFile with no configuration, as the application and slp load them, and through the
    // stream flow with every column declared up front.
    const SharedLogFile full = LargeLogFile(LogFileFormat::Logfmt, FULL_TIER.rows);
    RegisterLoadFile("LoadFile on 1'000'000 logfmt log entries", FULL_TIER, full);
    RegisterStreaming(
        "Stream 1'000'000 logfmt log entries to LogTable (declared configuration)",
        FULL_TIER,
        full,
        LogfmtSpec(),
        StreamingOptions{.declaredConfiguration = true}
    );

    // Wide-row streaming benchmark, mirror of the JSON one. Stresses the per-field hot loop in LogfmtLineDecoder.
    // Nested array/object fields land as quoted JSON strings in logfmt (see Logfmt()), while the JSON parser flattens
    // an object into one column per field and so has a column more. Treat cross-format lines/s as broadly comparable,
    // not exactly.
    RegisterStreaming(
        "Stream 200'000 wide logfmt log entries to LogTable",
        FULL_TIER,
        MakeLazy<GeneratedLogFile>([] {
            return std::make_unique<GeneratedLogFile>(
                "test.logfmt",
                GenerateWideLogRecords(
                    200'000, /*columnCount=*/30, WIDE_FIXTURE_SEED, DeterministicBenchmarkTimestamps()
                ),
                test_common::Logfmt()
            );
        }),
        LogfmtSpec(),
        StreamingOptions{.iterations = FAST_LARGE_ITERATIONS}
    );
}

} // namespace bench
