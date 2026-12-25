#include <loglib/config/column.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/table/column_type_health.hpp>
#include <loglib/table/log_table.hpp>

#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** A line with the given keys and values. Each key is added to the index if it is not there. */
} // namespace

TEST_CASE("TagMatchesType rejects monostate for every declared type", "[column_type_health]")
{
    for (const ColumnType type :
         {ColumnType::Any,
          ColumnType::String,
          ColumnType::Boolean,
          ColumnType::Integer,
          ColumnType::Floating,
          ColumnType::Number,
          ColumnType::Time,
          ColumnType::Enumeration,
          ColumnType::Level})
    {
        CHECK_FALSE(TagMatchesType(CompactTag::Monostate, type));
    }
}

TEST_CASE("TagMatchesType accepts the comparators' native tags", "[column_type_health]")
{
    CHECK(TagMatchesType(CompactTag::OwnedString, ColumnType::Any));
    CHECK(TagMatchesType(CompactTag::Int64, ColumnType::Any));

    CHECK(TagMatchesType(CompactTag::Slice, ColumnType::String));
    CHECK(TagMatchesType(CompactTag::OwnedString, ColumnType::String));
    CHECK(TagMatchesType(CompactTag::DictRef, ColumnType::String));
    CHECK_FALSE(TagMatchesType(CompactTag::Int64, ColumnType::String));

    CHECK(TagMatchesType(CompactTag::Bool, ColumnType::Boolean));
    CHECK_FALSE(TagMatchesType(CompactTag::OwnedString, ColumnType::Boolean));

    CHECK(TagMatchesType(CompactTag::Int64, ColumnType::Integer));
    CHECK(TagMatchesType(CompactTag::Uint64, ColumnType::Integer));
    CHECK_FALSE(TagMatchesType(CompactTag::Double, ColumnType::Integer));

    CHECK(TagMatchesType(CompactTag::Double, ColumnType::Floating));
    CHECK_FALSE(TagMatchesType(CompactTag::Int64, ColumnType::Floating));

    CHECK(TagMatchesType(CompactTag::Int64, ColumnType::Number));
    CHECK(TagMatchesType(CompactTag::Double, ColumnType::Number));

    CHECK(TagMatchesType(CompactTag::Timestamp, ColumnType::Time));
    CHECK(TagMatchesType(CompactTag::Int64, ColumnType::Time));
    CHECK_FALSE(TagMatchesType(CompactTag::OwnedString, ColumnType::Time));

    CHECK(TagMatchesType(CompactTag::DictRef, ColumnType::Enumeration));
    CHECK_FALSE(TagMatchesType(CompactTag::OwnedString, ColumnType::Enumeration));
    CHECK(TagMatchesType(CompactTag::DictRef, ColumnType::Level));
    CHECK_FALSE(TagMatchesType(CompactTag::OwnedString, ColumnType::Level));
}

TEST_CASE("ComputeColumnTypeHealth is a stateless walk of borrowed rows", "[column_type_health]")
{
    auto source = MemorySource("");
    LineSource &sourceRef = *source;

    KeyIndex keys;
    std::vector<LogLine> lines;
    auto makeLine = [&](std::vector<std::pair<std::string, LogValue>> fields) {
        std::vector<std::pair<KeyId, LogValue>> sorted;
        sorted.reserve(fields.size());
        for (auto &field : fields)
        {
            sorted.emplace_back(keys.GetOrInsert(field.first), std::move(field.second));
        }
        std::ranges::sort(sorted, [](const auto &a, const auto &b) { return a.first < b.first; });
        return LogLine(std::move(sorted), sourceRef, lines.size());
    };

    lines.push_back(makeLine({{"value", LogValue{static_cast<int64_t>(1)}}}));
    lines.push_back(makeLine({{"value", LogValue{static_cast<int64_t>(2)}}}));
    lines.push_back(makeLine({{"value", LogValue{std::string("x")}}}));
    lines.push_back(makeLine({{"other", LogValue{static_cast<int64_t>(9)}}}));

    const Column column{
        .header = "value",
        .keys = {"value"},
        .printFormat = "{}",
        .type = ColumnType::Integer,
        .parseFormats = {},
        .visible = true,
        .levelMapping = {},
        .autoDetect = false,
    };

    const auto health = ComputeColumnTypeHealth(lines, keys, column);
    CHECK(health.totalSlots == 4);
    CHECK(health.presentSlots == 3);
    CHECK(health.matchingSlots == 2);

    Column keyless = column;
    keyless.keys.clear();
    const auto absentKeys = ComputeColumnTypeHealth(lines, keys, keyless);
    CHECK(absentKeys.totalSlots == 4);
    CHECK(absentKeys.presentSlots == 0);
    CHECK(absentKeys.matchingSlots == 0);
}

TEST_CASE("The health of all columns together equals the health of each column alone", "[column_type_health]")
{
    // Enough rows for several worker tasks. The first column has two keys, the second fits its type only in part, and
    // no row has the third.
    auto source = MemorySource("");
    KeyIndex keys;
    const KeyId oldId = keys.GetOrInsert("old_id");
    const KeyId newId = keys.GetOrInsert("new_id");
    const KeyId value = keys.GetOrInsert("value");
    constexpr size_t ROWS = 50'001;
    std::vector<LogLine> lines;
    lines.reserve(ROWS);
    for (size_t row = 0; row < ROWS; ++row)
    {
        std::vector<std::pair<KeyId, LogValue>> fields;
        fields.emplace_back(row % 2 == 0 ? oldId : newId, LogValue{static_cast<int64_t>(row)});
        if (row % 3 != 0)
        {
            fields.emplace_back(value, row % 5 == 0 ? LogValue{std::string("x")} : LogValue{static_cast<int64_t>(row)});
        }
        lines.emplace_back(std::move(fields), *source, row);
    }

    std::vector<Column> columns(3);
    columns[0].keys = {"old_id", "new_id"};
    columns[0].type = ColumnType::Integer;
    columns[1].keys = {"value"};
    columns[1].type = ColumnType::Integer;
    columns[2].keys = {"missing"};

    const std::vector<ColumnTypeHealth> health = ComputeColumnTypeHealth(lines, keys, std::span<const Column>(columns));
    REQUIRE(health.size() == columns.size());
    CHECK(health[0] == ColumnTypeHealth{.totalSlots = ROWS, .presentSlots = ROWS, .matchingSlots = ROWS});
    CHECK(health[1] == ColumnTypeHealth{.totalSlots = ROWS, .presentSlots = 33'334, .matchingSlots = 26'667});
    CHECK(health[2] == ColumnTypeHealth{.totalSlots = ROWS, .presentSlots = 0, .matchingSlots = 0});
    for (size_t index = 0; index < columns.size(); ++index)
    {
        CHECK(health[index] == ComputeColumnTypeHealth(lines, keys, columns[index]));
    }
}

TEST_CASE("Column health reads the next key of a column when the first one holds a null", "[column_type_health]")
{
    const auto source = MemorySource("");
    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.push_back(MakeLine({{"code", LogValue{std::monostate{}}}, {"status", LogValue{int64_t{1}}}}, keys, *source));
    lines.push_back(
        MakeLine({{"code", LogValue{std::monostate{}}}, {"status", LogValue{std::string("x")}}}, keys, *source)
    );
    lines.push_back(
        MakeLine({{"code", LogValue{std::monostate{}}}, {"status", LogValue{std::monostate{}}}}, keys, *source)
    );

    Column column;
    column.keys = {"code", "status"};
    column.type = ColumnType::Integer;

    CHECK(
        ComputeColumnTypeHealth(lines, keys, column) ==
        ColumnTypeHealth{.totalSlots = 3, .presentSlots = 2, .matchingSlots = 1}
    );
}

TEST_CASE("LogTable::ComputeColumnTypeHealth counts present and type-matching slots per column", "[column_type_health]")
{
    // A column that the user pinned to Integer, over data that mixes numbers and strings. Every row is present and only
    // the numbers match the type, so the application can report the mismatch.
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back({
        .header = "value",
        .keys = {"value"},
        .printFormat = "{}",
        .type = ColumnType::Integer,
        .parseFormats = {},
        .visible = true,
        .levelMapping = {},
        .autoDetect = false,
    });
    const ColumnLayout mgr(cfg.columns);

    LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // 5 rows total: 3 int slots, 1 string slot, 1 absent (monostate).
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("value");
    batch.lines.push_back(MakeLine({{"value", LogValue{static_cast<int64_t>(10)}}}, keys, *sourcePtr));
    batch.lines.push_back(MakeLine({{"value", LogValue{static_cast<int64_t>(20)}}}, keys, *sourcePtr));
    batch.lines.push_back(MakeLine({{"value", LogValue{static_cast<int64_t>(30)}}}, keys, *sourcePtr));
    batch.lines.push_back(MakeLine({{"value", LogValue{std::string("oops")}}}, keys, *sourcePtr));
    batch.lines.push_back(MakeLine({{"other", LogValue{static_cast<int64_t>(99)}}}, keys, *sourcePtr));
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 5);

    const auto health = table.ComputeColumnTypeHealth(0);
    CHECK(health.totalSlots == 5);
    CHECK(health.presentSlots == 4); // 3 ints + 1 string; the absent row doesn't count
    CHECK(health.matchingSlots == 3);
    CHECK(health.matchingSlots == 3); // only the 3 integers have the type of the column

    const std::vector<ColumnTypeHealth> all = table.ComputeAllColumnTypeHealth();
    REQUIRE(all.size() == table.ColumnCount());
    CHECK(all[0] == health);

    // Out-of-range index yields a zero-initialised snapshot.
    const auto empty = table.ComputeColumnTypeHealth(99);
    CHECK(empty.totalSlots == 0);
    CHECK(empty.presentSlots == 0);
    CHECK(empty.matchingSlots == 0);
}

TEST_CASE("LogTable::ComputeColumnTypeHealth treats Type::Any as matching every present slot", "[column_type_health]")
{
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back({
        .header = "value",
        .keys = {"value"},
        .printFormat = "{}",
        .type = ColumnType::Any,
        .parseFormats = {},
        .visible = true,
        .levelMapping = {},
        .autoDetect = false,
    });
    const ColumnLayout mgr(cfg.columns);

    LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("value");
    batch.lines.push_back(MakeLine({{"value", LogValue{std::string("x")}}}, keys, *sourcePtr));
    batch.lines.push_back(MakeLine({{"value", LogValue{static_cast<int64_t>(7)}}}, keys, *sourcePtr));
    AppendFixtureBatch(table, std::move(batch));

    const auto health = table.ComputeColumnTypeHealth(0);
    CHECK(health.totalSlots == 2);
    CHECK(health.presentSlots == 2);
    CHECK(health.matchingSlots == 2);
}
