#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/table/internal/column_type_inference.hpp>

#include <loglib_test/common.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace loglib;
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
        .header = "x", .keys = {"x"}, .printFormat = "{}", .type = ColumnType::Any, .autoDetect = true
    };
    const Column anyPinned{
        .header = "x", .keys = {"x"}, .printFormat = "{}", .type = ColumnType::Any, .autoDetect = false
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
    EnumColumnHealth health{.totalSlots = 10, .longValueSlots = 1, .wrongTypeSlots = 0};
    CHECK_FALSE(health.ShouldDemote(0.01, 50));
    health.totalSlots = 100;
    health.longValueSlots = 2;
    CHECK(health.ShouldDemote(0.01, 50));
    health.longValueSlots = 0;
    CHECK_FALSE(health.ShouldDemote(0.01, 50));
}

TEST_CASE("ColumnTypeInference encodes a pinned Enumeration column as DictRef", "[column_type_inference]")
{
    const TestLogFile testFile("column_type_inference_encode.json");
    testFile.Write("a\nb\n");
    auto source = std::make_unique<FileLineSource>(testFile.GetFilePath());
    LineSource &sourceRef = *source;

    KeyIndex keys;
    std::vector<LogLine> lines;
    auto makeLine = [&](const std::string &value) {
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
