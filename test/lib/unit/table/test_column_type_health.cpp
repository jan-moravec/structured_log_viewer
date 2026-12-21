#include <loglib/config/column.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/table/column_type_health.hpp>
#include <loglib/table/log_table.hpp>

#include <loglib_test/common.hpp>
#include <loglib_test/table_fixture.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

// Helper that builds a LogLine bound to @p keys, inserting each (key, value) pair via
// GetOrInsert so the test does not have to spell KeyIds explicitly.
LogLine MakeLine(KeyIndex &keys, LineSource &source, const std::vector<std::pair<std::string, LogValue>> &fields)
{
    std::vector<std::pair<KeyId, LogValue>> sorted;
    sorted.reserve(fields.size());
    for (const auto &[key, value] : fields)
    {
        sorted.emplace_back(keys.GetOrInsert(key), value);
    }
    std::ranges::sort(sorted, [](const auto &a, const auto &b) { return a.first < b.first; });
    return {std::move(sorted), source, 0};
}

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
    const TestLogFile testFile("column_type_health_direct.json");
    testFile.Write("");
    auto source = std::make_unique<FileLineSource>(testFile.GetFilePath());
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

TEST_CASE(
    "LogTable::ComputeColumnTypeHealth counts present and type-matching slots per column",
    "[column_type_health][log_table][diagnostics]"
)
{
    // User-pinned `Type::Integer` column over data that mixes ints
    // and strings: the diagnostic should report all rows present and
    // only the int rows as matching, so the UI can flag the mismatch.
    const MemoryLogFile testFile("column_health_int_vs_string.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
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

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // 5 rows total: 3 int slots, 1 string slot, 1 absent (monostate).
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("value");
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{static_cast<int64_t>(10)}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{static_cast<int64_t>(20)}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{static_cast<int64_t>(30)}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{std::string("oops")}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"other", LogValue{static_cast<int64_t>(99)}}}));
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 5);

    const auto health = table.ComputeColumnTypeHealth(0);
    CHECK(health.totalSlots == 5);
    CHECK(health.presentSlots == 4);  // 3 ints + 1 string; the absent row doesn't count
    CHECK(health.matchingSlots == 3); // only the 3 ints match `Type::Integer`

    // Out-of-range index yields a zero-initialised snapshot.
    const auto empty = table.ComputeColumnTypeHealth(99);
    CHECK(empty.totalSlots == 0);
    CHECK(empty.presentSlots == 0);
    CHECK(empty.matchingSlots == 0);
}

TEST_CASE(
    "LogTable::ComputeColumnTypeHealth treats Type::Any as matching every present slot",
    "[column_type_health][log_table][diagnostics][type_any]"
)
{
    const MemoryLogFile testFile("column_health_any.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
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

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("value");
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{std::string("x")}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{static_cast<int64_t>(7)}}}));
    AppendFixtureBatch(table, std::move(batch));

    const auto health = table.ComputeColumnTypeHealth(0);
    CHECK(health.totalSlots == 2);
    CHECK(health.presentSlots == 2);
    CHECK(health.matchingSlots == 2);
}
