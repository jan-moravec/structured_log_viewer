// The parser converts a key to timestamps when its name marks a time and no configured column uses it. These tests
// check which keys that covers, that the result is the same in every batch, and that a key which shows up late is
// handled like one that was there from the start.

#include <loglib_test/format_specs.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>
#include <loglib_test/time_conversion_paths.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/config/column.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** The column of a table that has this header, or the column count when there is none. */
[[nodiscard]] size_t ColumnOf(const LogTable &table, const std::string &header)
{
    for (size_t column = 0; column < table.ColumnCount(); ++column)
    {
        if (table.ColumnHeader(column) == header)
        {
            return column;
        }
    }
    return table.ColumnCount();
}

} // namespace

TEST_CASE("Time key names are matched without regard to case", "[automatic_time_keys]")
{
    for (const char *name : {"timestamp", "TimeStamp", "time", "TIME", "ts", "@timestamp", "datetime", "created_at"})
    {
        CHECK(IsTimeKeyName(name));
    }
    for (const char *name : {"t", "times", "timestamps", "", "date", "message"})
    {
        CHECK_FALSE(IsTimeKeyName(name));
    }
}

TEST_CASE("A key that a configured column of another type uses is not converted", "[automatic_time_keys]")
{
    std::string bytes;
    for (int i = 0; i < 50; ++i)
    {
        bytes += std::format(R"({{"ts":"2026-01-01T10:00:{:02}Z","n":{}}})", i, i) + "\n";
    }
    const std::string fileText = bytes;

    LogTable table;
    table.SetLayout(
        loglib::ColumnLayout({Column{.header = "ts", .keys = {"ts"}, .type = ColumnType::String, .autoDetect = false}})
    );
    const ParseOutcome outcome =
        ParseIntoTable(table, IndexedMemorySource(fileText), JsonSpec(), ParserOptionsFor(table));
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);

    REQUIRE(outcome.errors.empty());
    REQUIRE(table.RowCount() == 50);
    const size_t column = ColumnOf(table, "ts");
    REQUIRE(column < table.ColumnCount());
    CHECK(table.Layout().Columns()[column].type == ColumnType::String);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK_FALSE(std::holds_alternative<TimeStamp>(table.ValueAt(row, column)));
    }
}

TEST_CASE("A time key that appears late in a large file is converted by the workers", "[automatic_time_keys]")
{
    constexpr int ROWS = 20'000;
    constexpr int FIRST_WITH_KEY = 12'000;
    std::string bytes;
    for (int i = 0; i < ROWS; ++i)
    {
        if (i < FIRST_WITH_KEY)
        {
            bytes += std::format(R"({{"n":{}}})", i);
        }
        else
        {
            bytes += std::format(R"({{"n":{},"timestamp":"2026-01-01T10:{:02}:{:02}Z"}})", i, (i / 60) % 60, i % 60);
        }
        bytes += '\n';
    }
    const std::string fileText = bytes;

    for (const unsigned threads : {1U, 4U})
    {
        INFO("threads " << threads);
        const loglib::FormatSpec format = JsonSpec();
        std::vector<std::vector<KeyId>> claimed;
        {
            // Wraps a TableSink and records the time keys each batch claims, which the shared sinks do not.
            struct RecordingSink final : ParseSink
            {
                explicit RecordingSink(LogTable &table)
                    : inner(table)
                {
                }
                KeyIndex &Keys() override
                {
                    return inner.Keys();
                }
                void OnBatch(RowBatch batch) override
                {
                    claims.push_back(batch.convertedTimeKeys);
                    inner.OnBatch(std::move(batch));
                }
                void OnFinished(bool cancelled) override
                {
                    inner.OnFinished(cancelled);
                }
                TableSink inner;
                std::vector<std::vector<KeyId>> claims;
            };

            LogTable table;
            table.SetTimeSettings({.displayZone = TestTimeZone(), .sourceTime = {.zone = TestTimeZone()}});
            auto source = IndexedMemorySource(fileText);
            FileLineSource &sourceRef = *source;
            table.AddSource(std::move(source));
            RecordingSink sink(table);
            ParserOptions options = ParserOptionsFor(table);
            options.threads = threads;
            options.batchSizeBytes = 16 * 1024;
            ParseFile(sourceRef, format, sink, options);
            table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);

            REQUIRE(table.RowCount() == ROWS);
            REQUIRE(sink.claims.size() > 3);
            const size_t column = ColumnOf(table, "timestamp");
            REQUIRE(column < table.ColumnCount());
            CHECK(table.Layout().Columns()[column].type == ColumnType::Time);
            for (size_t row = 0; row < table.RowCount(); ++row)
            {
                const LogValue value = table.ValueAt(row, column);
                if (row < FIRST_WITH_KEY)
                {
                    CHECK(std::holds_alternative<std::monostate>(value));
                }
                else
                {
                    CHECK(std::holds_alternative<TimeStamp>(value));
                }
            }
            claimed = sink.claims;
            // The first batches hold no such key, so they list nothing. Later batches list it, and once listed it
            // stays.
            CHECK(claimed.front().empty());
            REQUIRE_FALSE(claimed.back().empty());
            bool listed = false;
            for (const auto &keys : claimed)
            {
                if (!keys.empty())
                {
                    listed = true;
                }
                else
                {
                    CHECK_FALSE(listed);
                }
            }
        }
    }
}

TEST_CASE("A key named time that holds integers stays numbers in a Time column", "[automatic_time_keys]")
{
    std::string bytes;
    for (int i = 0; i < 3000; ++i)
    {
        bytes += std::format(R"({{"time":{},"n":{}}})", 1'700'000'000 + i, i) + "\n";
    }
    const std::string fileText = bytes;

    const loglib::FormatSpec format = JsonSpec();
    const PathLoad load = LoadFileViaPath(TimePath::TableSink, format, IndexedMemorySource(fileText), 4, 16 * 1024, {});
    const LogTable &table = *load.table;
    REQUIRE(table.RowCount() == 3000);
    const size_t column = ColumnOf(table, "time");
    REQUIRE(column < table.ColumnCount());
    CHECK(table.Layout().Columns()[column].type == ColumnType::Time);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const LogValue value = table.ValueAt(row, column);
        REQUIRE((std::holds_alternative<std::int64_t>(value) || std::holds_alternative<std::uint64_t>(value)));
    }
}

TEST_CASE("A stream converts a time key that appears after the first batch", "[automatic_time_keys][stream]")
{
    std::string bytes;
    for (int i = 0; i < 600; ++i)
    {
        if (i < 400)
        {
            bytes += std::format(R"({{"n":{}}})", i);
        }
        else
        {
            bytes += std::format(R"({{"n":{},"ts":"2026-01-01T10:00:{:02}Z"}})", i, i % 60);
        }
        bytes += '\n';
    }

    LogTable table;
    table.SetTimeSettings({.displayZone = TestTimeZone(), .sourceTime = {.zone = TestTimeZone()}});
    auto producer = std::make_unique<InMemoryBytesProducer>(bytes, 4096);
    auto source = std::make_unique<StreamLineSource>("memory.log");
    const ParseOutcome outcome =
        ParseIntoTable(table, *producer, std::move(source), JsonSpec(), ParserOptionsFor(table));
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);

    REQUIRE(outcome.errors.empty());
    REQUIRE(table.RowCount() == 600);
    const size_t column = ColumnOf(table, "ts");
    REQUIRE(column < table.ColumnCount());
    CHECK(table.Layout().Columns()[column].type == ColumnType::Time);
    for (size_t row = 400; row < table.RowCount(); ++row)
    {
        CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(row, column)));
    }
}

namespace
{

[[nodiscard]] LogConfiguration TimeConfiguration(const std::string &key = "ts")
{
    LogConfiguration configuration;
    Column ts;
    ts.header = key;
    ts.keys = {key};
    ts.type = ColumnType::Time;
    ts.printFormat = "%F %T";
    ts.parseFormats = {"%F %T"};
    configuration.columns.push_back(ts);
    return configuration;
}

constexpr const char *TIME_LINES = "{\"ts\":\"2026-01-15 12:00:00\"}\n{\"ts\":\"2026-01-15 12:00:01\"}\n";

/**
 * Parses two lines with a time value into a table and checks the time cells. The key is ts, a name that marks a time,
 * or when, which does not. Returns whether the table had to convert a column.
 */
[[nodiscard]] bool ParseTimeLinesIntoTable(bool passTimeColumns, const std::string &key)
{
    std::string bytes = TIME_LINES;
    if (key != "ts")
    {
        bytes.replace(bytes.find("ts"), 2, key);
        bytes.replace(bytes.find("ts"), 2, key);
    }
    auto source = MemorySource(bytes, "automatic_time_keys.jsonl");
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.SetLayout(loglib::ColumnLayout(TimeConfiguration(key).columns));
    table.AddSource(std::move(source));

    ParserOptions options;
    if (passTimeColumns)
    {
        options.columns = table.Layout().Columns();
    }
    AppendingSink sink(table);
    ParseFile(*sourcePtr, JsonSpec(), sink, options);

    REQUIRE(table.RowCount() == 2);
    REQUIRE(table.ColumnCount() >= 1);
    CHECK(table.ColumnHeader(0) == key);
    for (std::size_t row = 0; row < 2; ++row)
    {
        CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(row, 0)));
    }
    return sink.tableConvertedColumns;
}

/** Parses JSON Lines into the sink as a stream read five bytes at a time. The source must outlive the sink. */
void ParseJsonStream(
    const std::string &bytes, StreamLineSource &source, CollectingSink &sink, const ParserOptions &options = {}
)
{
    InMemoryBytesProducer producer(bytes, 5);
    ParseStream(producer, source, JsonSpec(), sink, options);
}

} // namespace

TEST_CASE("Every batch lists the time keys the parser converted", "[automatic_time_keys][time_keys]")
{
    ParserOptions options;
    options.columns = TimeConfiguration().columns;
    Column second;
    second.header = "when";
    second.keys = {"when", "ts"};
    second.type = ColumnType::Time;
    second.parseFormats = {"%F %T"};
    options.columns.push_back(second);

    const std::string bytes = TIME_LINES;
    SECTION("a file")
    {
        auto source = MemorySource(bytes, "automatic_time_keys.jsonl");
        CollectingSink sink;
        ParseFile(*source, JsonSpec(), sink, options);
        REQUIRE_FALSE(sink.batches.empty());
        const KeyId ts = sink.Keys().Find("ts");
        const KeyId when = sink.Keys().Find("when");
        REQUIRE(ts != INVALID_KEY_ID);
        REQUIRE(when != INVALID_KEY_ID);
        std::vector<KeyId> expected = {ts, when};
        std::ranges::sort(expected);
        for (const RowBatch &batch : sink.batches)
        {
            CHECK(batch.convertedTimeKeys == expected);
        }
    }
    SECTION("a stream")
    {
        StreamLineSource source("memory.log");
        CollectingSink sink;
        ParseJsonStream(bytes, source, sink, options);
        REQUIRE_FALSE(sink.batches.empty());
        std::vector<KeyId> expected = {sink.Keys().Find("ts"), sink.Keys().Find("when")};
        std::ranges::sort(expected);
        for (const RowBatch &batch : sink.batches)
        {
            CHECK(batch.convertedTimeKeys == expected);
        }
    }
    SECTION("an empty input still carries the list")
    {
        StreamLineSource source("memory.log");
        CollectingSink sink;
        ParseJsonStream("", source, sink, options);
        REQUIRE(sink.batches.size() == 1);
        CHECK(sink.batches[0].convertedTimeKeys.size() == 2);
    }
    SECTION("no columns give the keys that are named like times, from the first batch")
    {
        StreamLineSource source("memory.log");
        CollectingSink sink;
        ParseJsonStream(bytes, source, sink);
        REQUIRE_FALSE(sink.batches.empty());
        const std::vector<KeyId> expected = {sink.Keys().Find("ts")};
        for (const RowBatch &batch : sink.batches)
        {
            CHECK(batch.convertedTimeKeys == expected);
        }
    }
    SECTION("a key that a configured column of another type uses is not converted")
    {
        ParserOptions textOptions;
        textOptions.columns.push_back(Column{.header = "ts", .keys = {"ts"}, .type = ColumnType::String});
        StreamLineSource source("memory.log");
        CollectingSink sink;
        ParseJsonStream(bytes, source, sink, textOptions);
        for (const RowBatch &batch : sink.batches)
        {
            CHECK(batch.convertedTimeKeys.empty());
        }
    }
}

TEST_CASE(
    "A parse without columns still gives time cells for a Time column whose key is not named like a time",
    "[automatic_time_keys][time_keys]"
)
{
    CHECK(ParseTimeLinesIntoTable(false, "when"));
}

TEST_CASE(
    "A parse with time columns gives the same cells without a table-side back-fill", "[automatic_time_keys][time_keys]"
)
{
    CHECK_FALSE(ParseTimeLinesIntoTable(true, "when"));
}

TEST_CASE(
    "A parse without columns converts a key named like a time, so the table has nothing to convert",
    "[automatic_time_keys][time_keys]"
)
{
    CHECK_FALSE(ParseTimeLinesIntoTable(false, "ts"));
}
