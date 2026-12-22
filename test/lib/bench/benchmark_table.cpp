// LogTable benchmarks: formatting the cells of a column, a stream that keeps only the newest rows, and the enum
// detection of a streaming parse. See CONTRIBUTING.md ## Benchmarking.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include "table_inputs.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/row_memory.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;
using test_common::GenerateRandomLogRecords;

namespace bench
{

namespace
{

/** Formats every cell of one column. The check is that every cell has text and the first one looks like its type. */
void RegisterFormatting(
    const Tier &tier,
    const SharedMixed &table,
    const char *label,
    std::size_t column,
    std::string firstPrefix,
    std::size_t rows,
    int iterations
)
{
    RegisterLarge(
        std::string("LogTable cell formatting, ") + label + " column, " + CountText(rows) + " rows",
        tier,
        LargeBenchmark<MixedTable, std::size_t>{
            .input = table,
            .run =
                [column, rows](MixedTable &fixture) {
                    std::size_t characters = 0;
                    for (std::size_t row = 0; row < rows; ++row)
                    {
                        characters += fixture.table->FormattedValueAt(row, column).size();
                    }
                    benchmark::DoNotOptimize(characters);
                    return characters;
                },
            .report =
                [column,
                 firstPrefix = std::move(firstPrefix),
                 rows](benchmark::State &state, MixedTable &fixture, const std::size_t &characters) {
                    const LogTable &logTable = *fixture.table;
                    if (characters < rows || !logTable.FormattedValueAt(0, column).starts_with(firstPrefix))
                    {
                        Fail(
                            state,
                            "a cell did not format as expected: " + std::to_string(characters) +
                                " characters, first cell '" + logTable.FormattedValueAt(0, column) + "'"
                        );
                        return;
                    }
                    SetThroughput(state, rows);
                },
            .iterations = iterations,
        }
    );
}

/**
 * A batch of count rows with one Integer cell, backed by lines appended to the stream source. The cell holds the line
 * number, so the surviving rows can be told after eviction.
 */
RowBatch MakeStreamBatch(
    StreamLineSource &source, KeyId valueKey, std::size_t firstLineId, std::size_t count, bool declareKey
)
{
    RowBatch batch;
    batch.firstLineNumber = firstLineId;
    if (declareKey)
    {
        batch.newKeys.emplace_back("value");
    }
    batch.lines.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        const std::size_t lineId = source.AppendLine("row " + std::to_string(firstLineId + i), std::string{});
        std::vector<CompactLogValue> values;
        values.push_back(CompactLogValue::MakeInt64(static_cast<std::int64_t>(lineId)).WithKey(valueKey));
        batch.lines.emplace_back(std::move(values), source, lineId);
    }
    return batch;
}

/**
 * A stream of rows into a LogTable that keeps the newest tenth, evicting after every batch of 1000, as a live tail with
 * a retention limit does. Building the batch is the parser's work and is not timed; the figure is AppendBatch and
 * EvictPrefixRows.
 */
void RegisterRetention(const Tier &tier)
{
    constexpr std::size_t BATCH = 1000;
    const std::size_t keep = tier.rows / 10;
    RegisterLarge(
        "Stream " + CountText(tier.rows) + " rows into a LogTable that keeps the newest " + CountText(keep),
        tier,
        LargeBenchmark<NoInput, double>{
            .input = NoInputs(),
            // Returns the time of the table calls in seconds.
            .run =
                [rows = tier.rows, keep](NoInput & /*input*/) {
                    auto owned = std::make_unique<StreamLineSource>(std::filesystem::path("retention"));
                    StreamLineSource &source = *owned;
                    LogTable table;
                    table.AddSource(std::move(owned));
                    const KeyId valueKey = table.Keys().GetOrInsert(std::string_view("value"));
                    std::chrono::steady_clock::duration timed{};
                    for (std::size_t firstLine = 1; firstLine <= rows; firstLine += BATCH)
                    {
                        RowBatch batch = MakeStreamBatch(source, valueKey, firstLine, BATCH, firstLine == 1);
                        const auto start = std::chrono::steady_clock::now();
                        AppendFixtureBatch(table, std::move(batch));
                        if (table.RowCount() > keep)
                        {
                            table.EvictPrefixRows(table.RowCount() - keep);
                        }
                        timed += std::chrono::steady_clock::now() - start;
                    }
                    if (table.RowCount() != keep ||
                        !std::cmp_equal(std::get<std::int64_t>(table.ValueAt(0, 0)), rows - keep + 1))
                    {
                        throw std::runtime_error("the table did not keep the newest rows");
                    }
                    return std::chrono::duration<double>(timed).count();
                },
            .report =
                [rows = tier.rows](benchmark::State &state, NoInput & /*input*/, const double & /*seconds*/) {
                    SetThroughput(state, rows);
                },
            .seconds = [](const double &seconds) { return seconds; },
        }
    );
}

struct EnumInput
{
    std::unique_ptr<GeneratedLogFile> file;
    std::shared_ptr<const LogConfiguration> configuration;
};

/** One streaming parse into a fresh LogTable, kept alive so the counters can read the last one after the timed loop. */
struct EnumRun
{
    std::unique_ptr<loglib::LogTable> table;
};

/**
 * Enum auto-detection: a handful of distinct level values across many rows. The timed part is the streaming parse
 * into a fresh table; the counters report the DictRef fraction and the dictionary heap bytes.
 */
void RegisterEnumBenchmark()
{
    const auto input = MakeLazy<EnumInput>([] {
        auto created = std::make_unique<EnumInput>();
        created->file = std::make_unique<GeneratedLogFile>(
            "bench_json_enum.jsonl",
            GenerateRandomLogRecords(20'000, LARGE_FIXTURE_SEED, DeterministicBenchmarkTimestamps()),
            test_common::JsonLines()
        );
        InitializeTimezoneData();
        created->configuration = MakeTimestampConfiguration();
        return created;
    });
    RegisterSmall("Enum auto-detection over 20000 lines", FULL_TIER, [input](benchmark::State &state) {
        EnumInput &fixture = input->Get();
        EnumRun run;
        for (const auto _ : state)
        {
            run.table.reset();
            run.table = std::make_unique<loglib::LogTable>(ColumnLayout(fixture.configuration->columns));
            run.table->SetTimeSettings({.displayZone = TestTimeZone(), .sourceTime = {.zone = TestTimeZone()}});

            auto sourceForTable = std::make_unique<FileLineSource>(fixture.file->Path());
            FileLineSource *parseSource = sourceForTable.get();
            run.table->AddSource(std::move(sourceForTable));

            StreamSink sink;
            sink.table = run.table.get();
            ParserOptions opts;
            opts.columns = fixture.configuration->columns;
            opts.sourceTime.zone = run.table->TimeSettings().sourceTime.zone;
            ParseFile(*parseSource, JsonSpec(), sink, opts);
        }

        const loglib::LogTable &table = *run.table;
        const KeyId levelKey = table.Keys().Find("level");
        const auto &columns = table.Layout().Columns();
        const auto levelColumn = std::ranges::find_if(columns, [](const auto &c) {
            return std::ranges::find(c.keys, std::string("level")) != c.keys.end();
        });
        // The level column auto-promotes from Enumeration to the canonical Level type once enough dictionary
        // entries map to a LogLevel; either terminal enum-like state is accepted.
        const bool levelIsEnumeration = levelColumn != columns.end() && (levelColumn->type == ColumnType::Enumeration ||
                                                                         levelColumn->type == ColumnType::Level);
        std::size_t dictRefValues = 0;
        if (levelKey != INVALID_KEY_ID)
        {
            for (const LogLine &line : table.Data().Lines())
            {
                dictRefValues += line.EnumValueIdOf(levelKey).has_value() ? 1 : 0;
            }
        }
        if (table.RowCount() != fixture.file->RecordCount() || !levelIsEnumeration || dictRefValues != table.RowCount())
        {
            Fail(state, "the level column was not enum-encoded on every row");
            return;
        }
        const loglib_test::RowMemory memory = loglib_test::MeasureRowMemory(table);
        state.counters["dict_ref_values"] = static_cast<double>(dictRefValues);
        state.counters["dict_ref_pct"] =
            100.0 * static_cast<double>(dictRefValues) / static_cast<double>(table.RowCount());
        state.counters["dictionary_heap_bytes"] = static_cast<double>(memory.enumDictionaries);
        state.counters["row_memory_bytes"] = static_cast<double>(memory.Total());
        SetThroughput(state, table.RowCount());
    });
}

} // namespace

void RegisterTableBenchmarks()
{
    const SharedMixed full = SharedMixedTable(FULL_TIER);
    // A Time cell takes about 4 microseconds to format, so it uses fewer rows to stay within the time of one benchmark.
    // Time cells show in the local time zone, where the first one may still fall in 2025, so its check only looks for
    // the century.
    constexpr std::size_t TIME_FORMAT_ROWS = 100'000;
    RegisterFormatting(FULL_TIER, full, "Time", TIME_COLUMN, "20", TIME_FORMAT_ROWS, 1);
    RegisterFormatting(FULL_TIER, full, "integer", COUNT_COLUMN, "", FULL_TIER.rows, FAST_LARGE_ITERATIONS);
    RegisterFormatting(FULL_TIER, full, "double", RATIO_COLUMN, "", FULL_TIER.rows, FAST_LARGE_ITERATIONS);
    RegisterFormatting(FULL_TIER, full, "enumeration", REGION_COLUMN, "", FULL_TIER.rows, FAST_LARGE_ITERATIONS);

    RegisterRetention(FULL_TIER);
    RegisterRetention(SMOKE_TIER);
    RegisterEnumBenchmark();
}

} // namespace bench
