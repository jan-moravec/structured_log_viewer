#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/table/internal/column_type_inference.hpp>
#include <loglib/table/log_table.hpp>

#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;
using namespace loglib::internal;

TEST_CASE("TypeFromNonStringCounts picks a terminal type from tag counts", "[column_type_inference]")
{
    CHECK(TypeFromNonStringCounts(0, 0, 0, 0, 0) == ColumnType::Any);
    CHECK(TypeFromNonStringCounts(0, 0, 0, 4, 0) == ColumnType::Boolean);
    CHECK(TypeFromNonStringCounts(3, 0, 0, 0, 0) == ColumnType::Integer);
    CHECK(TypeFromNonStringCounts(0, 2, 0, 0, 0) == ColumnType::Integer);
    CHECK(TypeFromNonStringCounts(0, 0, 5, 0, 0) == ColumnType::Floating);
    CHECK(TypeFromNonStringCounts(1, 0, 1, 0, 0) == ColumnType::Number);
    CHECK(TypeFromNonStringCounts(1, 0, 0, 1, 0) == ColumnType::Any);
    // Strings too long for an enumeration are text, and text mixed with other kinds is Any.
    CHECK(TypeFromNonStringCounts(0, 0, 0, 0, 3) == ColumnType::String);
    CHECK(TypeFromNonStringCounts(2, 0, 0, 0, 1) == ColumnType::Any);
    CHECK(TypeFromNonStringCounts(0, 0, 0, 2, 1) == ColumnType::Any);
}

TEST_CASE("TakesPartInDetection covers enum, level, and auto-detect Any", "[column_type_inference]")
{
    const Column anyAuto{
        .header = "x",
        .keys = {"x"},
        .printFormat = "{}",
        .type = ColumnType::Any,
        .autoDetect = true,
    };
    const Column anyPinned{
        .header = "x",
        .keys = {"x"},
        .printFormat = "{}",
        .type = ColumnType::Any,
        .autoDetect = false,
    };
    const Column enumeration{.header = "x", .keys = {"x"}, .printFormat = "{}", .type = ColumnType::Enumeration};
    const Column level{.header = "x", .keys = {"x"}, .printFormat = "{}", .type = ColumnType::Level};
    const Column integer{.header = "x", .keys = {"x"}, .printFormat = "{}", .type = ColumnType::Integer};

    CHECK(TakesPartInDetection(anyAuto));
    CHECK_FALSE(TakesPartInDetection(anyPinned));
    CHECK(TakesPartInDetection(enumeration));
    CHECK(TakesPartInDetection(level));
    CHECK_FALSE(TakesPartInDetection(integer));
}

TEST_CASE("ColumnEvidence::Observe caps distinct values and long strings", "[column_type_inference]")
{
    ColumnEvidence tracker{2, 8};
    tracker.presenceCount = 1;
    tracker.Observe("ok");
    CHECK(tracker.seen.size() == 1);
    CHECK(tracker.seen.contains(std::string_view{"ok"}));

    tracker.presenceCount = 2;
    tracker.Observe("ok");
    CHECK(tracker.seen.size() == 1);

    tracker.presenceCount = 3;
    tracker.Observe("also");
    CHECK(tracker.seen.size() == 2);
    CHECK_FALSE(tracker.killed);

    tracker.presenceCount = 4;
    tracker.Observe("third");
    CHECK(tracker.killed);
    CHECK(tracker.seen.empty());
}

TEST_CASE("ColumnEvidence::Observe accrues long values until the health budget kills", "[column_type_inference]")
{
    ColumnEvidence tracker{8, 4};
    for (size_t i = 0; i < ENUM_HEALTH_MIN_SAMPLES; ++i)
    {
        ++tracker.presenceCount;
        tracker.Observe("toolong");
    }
    CHECK(tracker.killed);
    CHECK(tracker.longValueCount >= ENUM_HEALTH_MIN_SAMPLES);
}

TEST_CASE("EnumColumnHealth::ShouldDemote waits for minSamples then applies the ratio", "[column_type_inference]")
{
    EnumColumnHealth health{.totalSlots = 10, .longValueSlots = 1, .wrongTypeSlots = 0, .valueRows = {}};
    CHECK_FALSE(health.ShouldDemote(0.01, 50));
    health.totalSlots = 100;
    health.longValueSlots = 2;
    CHECK(health.ShouldDemote(0.01, 50));
    health.longValueSlots = 0;
    CHECK_FALSE(health.ShouldDemote(0.01, 50));
}

TEST_CASE("ColumnTypeInference encodes a pinned Enumeration column as DictRef", "[column_type_inference]")
{
    auto source = MemorySource("a\nb\n");
    LineSource &sourceRef = *source;

    KeyIndex keys;
    std::vector<LogLine> lines;
    const auto makeLine = [&](const std::string &value) {
        std::vector<std::pair<KeyId, LogValue>> sorted;
        sorted.emplace_back(keys.GetOrInsert("status"), LogValue{value});
        return LogLine(std::move(sorted), sourceRef, lines.size());
    };
    lines.push_back(makeLine("ok"));
    lines.push_back(makeLine("fail"));

    LogData data(std::move(source), std::move(lines), std::move(keys));

    LogConfiguration configuration;
    configuration.columns.push_back(
        Column{
            .header = "status",
            .keys = {"status"},
            .printFormat = "{}",
            .type = ColumnType::Enumeration,
            .parseFormats = {},
            .visible = true,
            .levelMapping = {},
            .autoDetect = false,
        }
    );
    ColumnLayout manager(configuration.columns);

    ColumnTypeInference inference;
    inference.Refresh(data, manager);
    inference.ApplyUserType(data, manager, 0, ColumnType::String);
    CHECK(manager.Columns()[0].type == ColumnType::Enumeration);

    const KeyId status = data.Keys().Find("status");
    REQUIRE(status != INVALID_KEY_ID);
    const EnumDictionary *dict = data.EnumDictionaries().Find(status);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == 2);

    const CompactLogValue *slot0 = data.Lines()[0].FindCompact(status);
    REQUIRE(slot0 != nullptr);
    CHECK(slot0->tag == CompactTag::DictRef);
}

namespace
{

/**
 * Rows of a column "flag", from first on. With alternate, every other row holds true and the rest hold 1. Without it,
 * every row holds 1.
 */
RowBatch MakeFlagBatch(LineSource &source, KeyId flagKey, size_t first, size_t count, bool alternate, bool declareKey)
{
    RowBatch batch;
    batch.firstLineNumber = first;
    if (declareKey)
    {
        batch.newKeys.emplace_back("flag");
    }
    batch.lines.reserve(count);
    for (size_t row = first; row < first + count; ++row)
    {
        const CompactLogValue value =
            alternate && row % 2 == 0 ? CompactLogValue::MakeBool(true) : CompactLogValue::MakeInt64(1);
        batch.lines.emplace_back(std::vector<CompactLogValue>{value.WithKey(flagKey)}, source, row);
    }
    return batch;
}

} // namespace

TEST_CASE("A column decided as a mix of booleans and numbers stays Any", "[column_type_inference]")
{
    auto source = std::make_unique<StreamLineSource>(std::filesystem::path("<test>"));
    StreamLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    const KeyId flagKey = table.Keys().GetOrInsert("flag");

    for (size_t batch = 0; batch < 3; ++batch)
    {
        AppendFixtureBatch(table, MakeFlagBatch(sourceRef, flagKey, (batch * 100) + 1, 100, true, batch == 0));
    }
    REQUIRE(table.ColumnCount() == 1);
    CHECK_FALSE(table.IsAwaitingDetection(0));
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);

    for (size_t batch = 3; batch < 6; ++batch)
    {
        AppendFixtureBatch(table, MakeFlagBatch(sourceRef, flagKey, (batch * 100) + 1, 100, false, false));
    }
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);

    FinalizeFixture(table);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
}

TEST_CASE("A mix of booleans and numbers in one batch of a file ends as Any", "[column_type_inference]")
{
    auto source = MemorySource("");
    FileLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    const KeyId flagKey = table.Keys().GetOrInsert("flag");

    RowBatch batch = MakeFlagBatch(sourceRef, flagKey, 1, 300, true, true);
    for (LogLine &line : MakeFlagBatch(sourceRef, flagKey, 301, 300, false, false).lines)
    {
        batch.lines.push_back(std::move(line));
    }
    AppendFixtureBatch(table, std::move(batch));
    FinalizeFixture(table);

    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
}

TEST_CASE("A column whose first values are too long for an enumeration is decided as String", "[column_type_inference]")
{
    auto source = MemorySource("");
    FileLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("message");
    for (size_t row = 0; row < 8; ++row)
    {
        const std::string text = std::string(MAX_ENUM_CANDIDATE_LEN + 1, 'x') + std::to_string(row);
        batch.lines.push_back(MakeLine({{"message", LogValue{text}}}, keys, sourceRef));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    CHECK_FALSE(table.IsAwaitingDetection(0));
}

namespace
{

/**
 * Rows of a file with one column that repeats three values. The row in the middle has a value that is too long for an
 * enumeration, which is few enough to be tolerated while rows arrive.
 */
RowBatch MakeBatchWithALongValue(
    const std::string &key, const std::array<std::string, 3> &values, KeyIndex &keys, LineSource &source
)
{
    constexpr size_t ROWS = 400;
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.push_back(key);
    for (size_t row = 0; row < ROWS; ++row)
    {
        const std::string text = row == ROWS / 2 ? std::string(MAX_ENUM_CANDIDATE_LEN + 1, 'x') : values.at(row % 3);
        batch.lines.push_back(MakeLine({{key, LogValue{text}}}, keys, source));
    }
    return batch;
}

} // namespace

TEST_CASE("A detected enumeration with a value over the length limit ends as String", "[column_type_inference]")
{
    auto source = MemorySource("");
    FileLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    AppendFixtureBatch(
        table, MakeBatchWithALongValue("message", {"started", "stopped", "failed"}, table.Keys(), sourceRef)
    );
    REQUIRE(table.ColumnCount() == 1);
    // The type does not change while rows can still arrive.
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    FinalizeFixture(table);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    CHECK(table.FormattedValueAt(0, 0) == "started");
    CHECK(table.FormattedValueAt(200, 0) == std::string(MAX_ENUM_CANDIDATE_LEN + 1, 'x'));

    // Detecting the finished column again gives the same answer.
    CHECK(table.SetColumnType(0, ColumnType::Any, true) == ColumnType::String);
    // The user can still choose the type.
    table.SetColumnType(0, ColumnType::Enumeration, false);
    FinalizeFixture(table);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
}

TEST_CASE("A level column keeps its type when a few values are too long", "[column_type_inference]")
{
    auto source = MemorySource("");
    FileLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    AppendFixtureBatch(table, MakeBatchWithALongValue("level", {"info", "warn", "error"}, table.Keys(), sourceRef));
    FinalizeFixture(table);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    CHECK(table.SetColumnType(0, ColumnType::Any, true) == ColumnType::Level);
}

TEST_CASE("LogTable::IsAwaitingDetection follows what detection has settled", "[column_type_inference]")
{
    auto source = std::make_unique<StreamLineSource>(std::filesystem::path("<test>"));
    StreamLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    const KeyId flagKey = table.Keys().GetOrInsert("flag");
    CHECK_FALSE(table.IsAwaitingDetection(0));

    // One row is too few to decide anything.
    AppendFixtureBatch(table, MakeFlagBatch(sourceRef, flagKey, 1, 1, true, true));
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.IsAwaitingDetection(0));
    CHECK_FALSE(table.IsAwaitingDetection(1));

    AppendFixtureBatch(table, MakeFlagBatch(sourceRef, flagKey, 2, 99, true, false));
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    CHECK_FALSE(table.IsAwaitingDetection(0));

    // An Any column the user chose is not waiting either.
    table.SetColumnType(0, ColumnType::Any, false);
    CHECK_FALSE(table.IsAwaitingDetection(0));

    // Handing a column back to detection starts over. With no rows left there is nothing to decide.
    table.EvictPrefixRows(100);
    CHECK(table.SetColumnType(0, ColumnType::Any, true) == ColumnType::Any);
    CHECK(table.IsAwaitingDetection(0));
}

TEST_CASE("LogTable::IsAwaitingDetection is false after a promotion to an enumeration", "[column_type_inference]")
{
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value : {"alpha", "beta", "alpha", "beta"})
    {
        lines.push_back(MakeLine({{"tier", std::string(value)}}, keys, *sourcePtr));
    }
    const LogTable table =
        TableFromData(LogData(std::move(source), std::move(lines), std::move(keys)), MakeUnknownColumnManager("tier"));

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.IsAwaitingDetection(0));
}
