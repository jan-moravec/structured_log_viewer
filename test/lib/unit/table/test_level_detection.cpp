#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/table/internal/timestamp_backfill.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

TEST_CASE("A level column with canonical values is detected as Level", "[level_detection]")
{
    // A level key whose values are level names makes the enumeration a level column.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // The batch repeats the values in turn.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Warn);
    CHECK(table.LevelAt(2, 0) == LogLevel::Error);
}

TEST_CASE("A promoted Level column asks for a move to the level slot", "[level_detection]")
{
    // The table only reports the move to the level slot and the consumer applies it, so that a view can follow the
    // columns.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // Batch 1: non-level column at index 0.
    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("body", std::string("hello"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].header == "body");

    // The second batch brings the level column. The move is reported and not yet made.
    const auto appendResult101 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    REQUIRE(table.Layout().Columns().size() == 2);
    CHECK(table.Layout().Columns()[0].header == "body");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
    CHECK(CANONICAL_LEVEL_COLUMN_INDEX == 1);

    // The application applies the moves inside its own column move signals.
    table.ApplyColumnMoves(appendResult101.columnMoves);
    REQUIRE(table.Layout().Columns().size() == 2);
    CHECK(table.Layout().Columns()[0].header == "body");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
}

TEST_CASE("The move to the level slot keeps the order of the other columns", "[level_detection]")
{
    // The Level column lands in its slot and pushes the previous column outward.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // Batch 1: three non-level columns.
    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("col_a", std::string("a"));
    firstRows.back().emplace_back("col_b", std::string("b"));
    firstRows.back().emplace_back("col_c", std::string("c"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 3);
    REQUIRE(table.Layout().Columns()[0].header == "col_a");
    REQUIRE(table.Layout().Columns()[1].header == "col_b");
    REQUIRE(table.Layout().Columns()[2].header == "col_c");

    // The second batch appends the level column at index 3.
    const auto appendResult102 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    REQUIRE(table.Layout().Columns().size() == 4);
    CHECK(table.Layout().Columns()[3].header == "level");
    CHECK(table.Layout().Columns()[3].type == ColumnType::Level);

    // The level column lands at index 1 and the two columns after it shift right.
    table.ApplyColumnMoves(appendResult102.columnMoves);

    REQUIRE(table.Layout().Columns().size() == 4);
    CHECK(table.Layout().Columns()[0].header == "col_a");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
    CHECK(table.Layout().Columns()[2].header == "col_b");
    CHECK(table.Layout().Columns()[3].header == "col_c");
    // Sanity: rank cache survives the move.
    CHECK(table.LevelAt(1, 1) == LogLevel::Info);
}

TEST_CASE("With several Level columns the first takes the level slot", "[level_detection]")
{
    // Only the first of two level columns may move to the level slot, or each move would push the previous one out
    // again.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // A column that is no level column, so that there is a move to make.
    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("body", std::string("hello"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 1);
    const size_t keyCountBeforeLevelBatch = keys.Size();
    REQUIRE(keyCountBeforeLevelBatch == 1);

    // Two level keys in one batch.
    std::vector<std::vector<std::pair<std::string, LogValue>>> levelRows;
    levelRows.reserve(6);
    const std::array<std::string_view, 3> values = {"info", "warn", "error"};
    for (size_t i = 0; i < 6; ++i)
    {
        const std::string value(values[i % values.size()]);
        levelRows.push_back({{"level", value}, {"severity", value}});
    }
    // The live key count makes both new keys appear in the batch.
    const auto appendResult103 =
        table.AppendBatch(BuildRowBatch(keys, *sourcePtr, levelRows, keyCountBeforeLevelBatch, 2));

    REQUIRE(table.Layout().Columns().size() == 3);

    table.ApplyColumnMoves(appendResult103.columnMoves);

    const auto &columns = table.Layout().Columns();
    REQUIRE(columns.size() == 3);

    // level comes before severity in the rows, so it takes the level slot.
    CHECK(columns[1].header == "level");
    CHECK(columns[1].type == ColumnType::Level);

    // severity stays where it was appended.
    CHECK(columns[2].header == "severity");
    CHECK(columns[2].type == ColumnType::Level);

    CHECK(columns[0].header == "body");

    // Both columns give the level of the first appended row.
    CHECK(table.LevelAt(1, 1) == LogLevel::Info);
    CHECK(table.LevelAt(1, 2) == LogLevel::Info);
    // Row 0 (body-only batch) has no level/severity value.
    CHECK_FALSE(table.LevelAt(0, 1).has_value());
    CHECK_FALSE(table.LevelAt(0, 2).has_value());
}

TEST_CASE("AppendBatch reports the move of a new Level column", "[level_detection]")
{
    // Three columns exist already, so the move goes over several places.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("col_a", std::string("a"));
    firstRows.back().emplace_back("col_b", std::string("b"));
    firstRows.back().emplace_back("col_c", std::string("c"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 3);

    const auto appendResult10 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    const KeyId levelKey = table.Keys().Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);

    REQUIRE(appendResult10.columnMoves.size() == 1);
    CHECK(appendResult10.columnMoves.front().from == 3);
    CHECK(appendResult10.columnMoves.front().to == CANONICAL_LEVEL_COLUMN_INDEX);
}

TEST_CASE("A new Level column already in the level slot asks for no move", "[level_detection]")
{
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("body", std::string("hello"));
    const auto appendResult104 = table.AppendBatch(BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));

    const auto appendResult11 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    REQUIRE(table.Layout().Columns().size() == 2);
    REQUIRE(table.Layout().Columns()[1].type == ColumnType::Level);
    CHECK(appendResult104.columnMoves.empty());
    CHECK(appendResult11.columnMoves.empty());

    table.ApplyColumnMoves(appendResult11.columnMoves);
    REQUIRE(table.Layout().Columns().size() == 2);
    CHECK(table.Layout().Columns()[0].header == "body");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
}

TEST_CASE("A column whose name is not a level name does not become a Level column", "[level_detection]")
{
    // The same values under a key that is not a level name.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "tier", {"info", "warn", "error"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.LevelAt(0, 0).has_value());
}

TEST_CASE("A level column with mostly unknown values stays an enumeration", "[level_detection]")
{
    // Too few of the values are level names.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // Only one of the five values is a level.
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "qux", "wat", "frob", "baz"}, 1, 10, true)
    );

    REQUIRE(table.RowCount() == 10);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
}

TEST_CASE("A pinned Level column ranks its values and keeps their raw text", "[level_detection]")
{
    // A pinned Level column with its own mapping keeps the raw strings in the dictionary. The rank cache holds the
    // levels.
    TableWithSource fixture({
        {
            .header = "lvl",
            .keys = {"lvl"},
            .printFormat = "{}",
            .type = ColumnType::Level,
            .parseFormats = {},
            .levelMapping = {{"PANIC", "Fatal"}, {"NOTICE", "Info"}},
        },
    });
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "lvl", {"NOTICE", "PANIC", "info"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // BuildEnumBatch cycles through values modulo size: row 0/3 = NOTICE, 1/4 = PANIC, 2/5 = info.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Fatal);
    CHECK(table.LevelAt(2, 0) == LogLevel::Info);

    // Raw strings preserved in the formatted-display path.
    CHECK(table.FormattedValueAt(0, 0) == "NOTICE");
    CHECK(table.FormattedValueAt(1, 0) == "PANIC");
}

TEST_CASE("A value that is no level has no level in a Level column", "[level_detection]")
{
    // One unknown value in five is within the tolerance. It stays in the dictionary and its rows have no level.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // Only qux is no level.
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error", "fatal", "qux"}, 1, 10, true)
    );

    REQUIRE(table.RowCount() == 10);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // BuildEnumBatch cycles values mod 5: row 0 = info, 1 = warn, 2 = error, 3 = fatal, 4 = qux.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Warn);
    CHECK(table.LevelAt(2, 0) == LogLevel::Error);
    CHECK(table.LevelAt(3, 0) == LogLevel::Fatal);
    CHECK_FALSE(table.LevelAt(4, 0).has_value());
    // Raw "qux" remains the visible value.
    CHECK(table.FormattedValueAt(4, 0) == "qux");
}

TEST_CASE("The key l with single letter levels is detected as Level", "[level_detection]")
{
    // l is a level key by its name, and i, w, e and f are short forms of the levels.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "l", {"i", "w", "e", "f"}, 1, 8, true));

    REQUIRE(table.RowCount() == 8);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // BuildEnumBatch cycles values mod 4: row 0 = i, 1 = w, 2 = e, 3 = f.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Warn);
    CHECK(table.LevelAt(2, 0) == LogLevel::Error);
    CHECK(table.LevelAt(3, 0) == LogLevel::Fatal);
    // Raw single-letter bytes preserved verbatim.
    CHECK(table.FormattedValueAt(0, 0) == "i");
    CHECK(table.FormattedValueAt(3, 0) == "f");
}

TEST_CASE("The key l with other values stays an enumeration", "[level_detection]")
{
    // A single letter key may mean something else, so the values decide.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // None of these is a level.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "l", {"red", "green", "blue"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.LevelAt(0, 0).has_value());
}
