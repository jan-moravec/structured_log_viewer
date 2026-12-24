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
#include <loglib/core/log_value.hpp>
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
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** One value for each row of a column. */
using Values = std::vector<std::string>;

/** The given number of rows that repeat the values in turn. */
Values Cycle(const Values &values, size_t rowCount)
{
    Values rows;
    rows.reserve(rowCount);
    for (size_t row = 0; row < rowCount; ++row)
    {
        rows.push_back(values[row % values.size()]);
    }
    return rows;
}

/** Rows with common levels only. */
Values CleanRows(size_t rowCount)
{
    return Cycle({"info", "info", "info", "warn", "error"}, rowCount);
}

/** Replaces every step-th row with the value, beginning at the row with index first. */
Values WithEvery(Values rows, size_t first, size_t step, const std::string &value)
{
    for (size_t row = first; row < rows.size(); row += step)
    {
        rows[row] = value;
    }
    return rows;
}

Values Joined(Values rows, const Values &more)
{
    rows.insert(rows.end(), more.begin(), more.end());
    return rows;
}

/** The type a level column ends up with when the values arrive batchRows at a time. */
ColumnType LevelColumnTypeOf(const Values &values, size_t batchRows)
{
    TableWithSource fixture;
    LogTable &table = fixture.table;
    for (size_t first = 0; first < values.size(); first += batchRows)
    {
        const auto begin = values.begin() + static_cast<std::ptrdiff_t>(first);
        const std::vector<std::string> batch(
            begin, begin + static_cast<std::ptrdiff_t>(std::min(batchRows, values.size() - first))
        );
        AppendFixtureBatch(
            table, BuildEnumBatch(table.Keys(), *fixture.source, "level", batch, first + 1, batch.size(), first == 0)
        );
    }
    FinalizeFixture(table);
    REQUIRE(table.RowCount() == values.size());
    REQUIRE(table.ColumnCount() == 1);
    return table.Layout().Columns()[0].type;
}

} // namespace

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

TEST_CASE("The type of a level column does not depend on how the rows are split into batches", "[level_detection]")
{
    // Each list passes the check at some of its rows and fails it at others.
    const auto [name, values] = GENERATE(
        table<std::string, Values>({
            {"one odd value first", {"http", "info", "warn", "error", "info", "warn", "info", "info", "error"}},
            {"one odd value last", {"info", "info", "warn", "error", "info", "warn", "info", "error", "http"}},
            {"an odd value twice", {"info", "info", "http", "warn", "error", "info", "warn", "http", "info"}},
            {"two odd values", {"info", "info", "warn", "error", "http", "warn", "smtp", "info", "error"}},
            {"levels after odd values", {"http", "http", "info", "warn", "error", "debug", "info", "warn", "error"}},
            {"odd values after levels", {"info", "warn", "error", "debug", "http", "smtp", "http", "info", "smtp"}},
        })
    );
    CAPTURE(name);

    const ColumnType inOneBatch = LevelColumnTypeOf(values, values.size());
    for (size_t batchRows = 1; batchRows < values.size(); ++batchRows)
    {
        CAPTURE(batchRows);
        CHECK(LevelColumnTypeOf(values, batchRows) == inOneBatch);
    }
}

TEST_CASE("A level column tolerates one row in a hundred without a level", "[level_detection]")
{
    struct Example
    {
        std::string name;
        Values values;
        ColumnType expected;
    };
    const auto example = GENERATE(
        values<Example>({
            {"a typo in 5 rows", WithEvery(CleanRows(5), 3, 5, "wran"), ColumnType::Level},
            {"a typo in 20 rows", WithEvery(CleanRows(20), 7, 20, "wran"), ColumnType::Level},
            {"a typo in 60 rows", WithEvery(CleanRows(60), 30, 60, "wran"), ColumnType::Level},
            {"a typo in the second of 200 rows", WithEvery(CleanRows(200), 1, 200, "wran"), ColumnType::Level},
            {"an odd value at row 51 of 40,000", WithEvery(CleanRows(40'000), 50, 40'000, "http"), ColumnType::Level},
            {"an odd value at row 30,001 of 40,000",
             WithEvery(CleanRows(40'000), 30'000, 40'000, "http"),
             ColumnType::Level},
            {"a broken value in every 200th of 40,000 rows",
             WithEvery(CleanRows(40'000), 10, 200, "in"),
             ColumnType::Level},
            {"exactly one row in a hundred", WithEvery(CleanRows(10'000), 0, 100, "audit"), ColumnType::Level},
            {"two odd values and then many clean rows", Joined({"boot", "init"}, CleanRows(20'000)), ColumnType::Level},
            {"many rows with one word that most levels stand beside",
             Cycle({"info", "http", "warn", "http", "error", "http", "debug", "info", "silly", "info"}, 20'000),
             ColumnType::Level},
            {"slightly more than one row in a hundred",
             WithEvery(CleanRows(10'000), 0, 99, "audit"),
             ColumnType::Enumeration},
            {"another word in 3 rows of 100", WithEvery(CleanRows(10'000), 0, 33, "audit"), ColumnType::Enumeration},
            {"another word in 8 rows of 100", WithEvery(CleanRows(10'000), 0, 12, "audit"), ColumnType::Enumeration},
            {"another word in half the rows", WithEvery(CleanRows(10'000), 0, 2, "access"), ColumnType::Enumeration},
            {"priorities of which one is a level",
             Cycle({"low", "medium", "high", "critical"}, 1'000),
             ColumnType::Enumeration},
            {"priorities that begin with the one that is a level",
             Joined({"critical", "critical"}, Cycle({"low", "medium", "high", "critical"}, 1'000)),
             ColumnType::Enumeration},
            {"two odd values and then few clean rows",
             Joined({"boot", "init"}, CleanRows(100)),
             ColumnType::Enumeration},
            {"clean rows and then as many without a level",
             Joined(CleanRows(20'000), Cycle({"access", "audit"}, 20'000)),
             ColumnType::Enumeration},
            {"no level at all", Cycle({"access"}, 2), ColumnType::Enumeration},
        })
    );
    CAPTURE(example.name);

    CHECK(LevelColumnTypeOf(example.values, example.values.size()) == example.expected);
    // About the first batch of a file, and a batch of a stream.
    CHECK(LevelColumnTypeOf(example.values, 2'622) == example.expected);
    CHECK(LevelColumnTypeOf(example.values, 250) == example.expected);
}

TEST_CASE("A level column stays a level column when some rows have no level", "[level_detection]")
{
    // One null among 60 rows, and a null in every fifth of 5,000 rows.
    const auto [rowCount, step] = GENERATE(table<size_t, size_t>({{60, 60}, {5'000, 5}}));
    CAPTURE(rowCount, step);
    const Values levels = CleanRows(rowCount);
    std::vector<std::vector<std::pair<std::string, LogValue>>> rows;
    rows.reserve(rowCount);
    for (size_t row = 0; row < rowCount; ++row)
    {
        rows.push_back({{"level", row % step == 0 ? LogValue{std::monostate{}} : LogValue{levels[row]}}});
    }

    TableWithSource fixture;
    LogTable &table = fixture.table;
    AppendFixtureBatch(table, BuildRowBatch(table.Keys(), *fixture.source, rows, 0, 1));
    FinalizeFixture(table);

    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
}

TEST_CASE("A level column can lose its type and get it back", "[level_detection]")
{
    TableWithSource fixture;
    LogTable &table = fixture.table;
    size_t nextRow = 1;
    const auto append = [&](const Values &values) {
        const LogTable::AppendBatchResult result = table.AppendBatch(
            BuildEnumBatch(table.Keys(), *fixture.source, "level", values, nextRow, values.size(), nextRow == 1)
        );
        nextRow += values.size();
        return result;
    };

    (void)append({"info", "INFO", "warn"});
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Level);
    CHECK(table.LevelAt(1, 0) == LogLevel::Info);

    const LogTable::AppendBatchResult lost = append({"audit", "audit"});
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.LevelAt(1, 0).has_value());
    CHECK(table.LevelRankCache(0) == nullptr);
    CHECK(table.FormattedValueAt(1, 0) == "INFO");
    REQUIRE(lost.events.size() == 1);
    CHECK(lost.events[0].kind == ColumnEvent::Kind::EnumDemoted);

    const LogTable::AppendBatchResult regained = append(CleanRows(300));
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    CHECK(table.LevelAt(1, 0) == LogLevel::Info);
    CHECK(table.LevelAt(8, 0) == LogLevel::Warn);
    REQUIRE(regained.events.size() == 1);
    CHECK(regained.events[0].kind == ColumnEvent::Kind::EnumPromoted);
}

TEST_CASE("A level column moves to the level slot only the first time it gets its type", "[level_detection]")
{
    TableWithSource fixture;
    LogTable &table = fixture.table;
    size_t nextRow = 1;
    const auto append = [&](const Values &levels) {
        std::vector<std::vector<std::pair<std::string, LogValue>>> rows;
        rows.reserve(levels.size());
        for (const std::string &level : levels)
        {
            rows.push_back({{"a", std::string("x")}, {"b", std::string("y")}, {"level", level}});
        }
        const LogTable::AppendBatchResult result = table.AppendBatch(
            BuildRowBatch(table.Keys(), *fixture.source, rows, nextRow == 1 ? 0 : table.Keys().Size(), nextRow)
        );
        nextRow += levels.size();
        table.ApplyColumnMoves(result.columnMoves);
        return result.columnMoves.size();
    };

    CHECK(append({"info", "warn"}) == 1);
    REQUIRE(table.ColumnHeader(1) == "level");
    // The user puts the column somewhere else.
    table.MoveColumn(1, 2);

    CHECK(append({"audit", "audit"}) == 0);
    CHECK(table.Layout().Columns()[2].type == ColumnType::Enumeration);
    CHECK(append(CleanRows(300)) == 0);
    CHECK(table.Layout().Columns()[2].type == ColumnType::Level);
    CHECK(table.ColumnHeader(2) == "level");
}

TEST_CASE("A level column that shares a key with an earlier column still counts its own rows", "[level_detection]")
{
    // Such a column is encoded apart from the others. Without the counts per value its one odd row would be too many.
    const auto column = [](const std::string &name, std::vector<std::string> keys) {
        return Column{
            .header = name,
            .keys = std::move(keys),
            .printFormat = "{}",
            .type = ColumnType::Enumeration,
            .parseFormats = {},
        };
    };
    TableWithSource fixture({column("first", {"a", "shared"}), column("level", {"level", "shared"})});
    std::vector<std::vector<std::pair<std::string, LogValue>>> rows(
        200, {{"a", std::string("p")}, {"level", std::string("info")}}
    );
    rows.push_back({{"level", std::string("wran")}});
    rows.push_back({{"shared", std::string("x")}});
    AppendFixtureBatch(fixture.table, BuildRowBatch(fixture.table.Keys(), *fixture.source, rows, 0, 1));

    const auto &columns = fixture.table.Layout().Columns();
    REQUIRE(columns.size() == 2);
    const auto level = std::ranges::find(columns, std::string("level"), &Column::header);
    REQUIRE(level != columns.end());
    CHECK(level->type == ColumnType::Level);
}

TEST_CASE("A Level type the user chose stays whatever the values are", "[level_detection]")
{
    TableWithSource fixture({
        {
            .header = "level",
            .keys = {"level"},
            .printFormat = "{}",
            .type = ColumnType::Level,
            .parseFormats = {},
            .autoDetect = false,
        },
    });
    LogTable &table = fixture.table;
    AppendFixtureBatch(
        table, BuildEnumBatch(table.Keys(), *fixture.source, "level", {"info", "access", "audit"}, 1, 300, true)
    );
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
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
