// CSV parser benchmarks; mirror of the JSON and logfmt large and wide streaming benchmarks via the shared
// benchmark_common.hpp. Lines/s is comparable across formats; MB/s is not (per-cell footprints differ). See
// CONTRIBUTING.md ## Benchmarking.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/sources.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>

#include <cstddef>
#include <memory>
#include <utility>

using namespace loglib_test;
using test_common::GenerateWideLogRecords;

namespace bench
{

void RegisterCsvBenchmarks()
{
    // Large-file streaming benchmark, mirror of the JSON one. Records stream straight to disk -- no 1M-record vector
    // ever materialises.
    // It is registered a second time at the smoke size.
    for (const Tier &tier : BOTH_TIERS)
    {
        RegisterStreaming(
            "Stream " + CountText(tier.rows) + " CSV log entries to LogTable",
            tier,
            LargeLogFile(LogFileFormat::Csv, tier.rows),
            CsvSpec()
        );
    }

    RegisterStreaming(
        "Stream 1'000'000 CSV log entries to LogTable (declared configuration)",
        FULL_TIER,
        LargeLogFile(LogFileFormat::Csv, FULL_TIER.rows),
        CsvSpec(),
        StreamingOptions{.declaredConfiguration = true}
    );

    // Wide-row streaming benchmark. Same records as the JSON one, but a nested object is one quoted compact-JSON cell
    // here while the JSON parser flattens it into one column per field, so JSON has a column more. Cross-format
    // lines/s is broadly -- not exactly -- comparable.
    RegisterStreaming(
        "Stream 200'000 wide CSV log entries to LogTable",
        FULL_TIER,
        MakeLazy<GeneratedLogFile>([] {
            auto records = GenerateWideLogRecords(
                200'000, /*columnCount=*/30, WIDE_FIXTURE_SEED, DeterministicBenchmarkTimestamps()
            );
            const test_common::RecordSchema schema = test_common::DeriveSchemaFromRecord(records.front());
            return std::make_unique<GeneratedLogFile>("test.csv", std::move(records), test_common::Csv(schema), schema);
        }),
        CsvSpec(),
        StreamingOptions{.iterations = FAST_LARGE_ITERATIONS}
    );
}

} // namespace bench
