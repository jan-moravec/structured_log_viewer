#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/parse/internal/parse_runtime.hpp>
#include <loglib/time/internal/timestamp_parsing.hpp>
#include <loglib/time/internal/timestamp_promotion.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;
using loglib::internal::PromoteLineTimestamps;
using loglib::internal::TimeColumnSpec;
using loglib::internal::TimeColumnState;
using loglib::internal::TimestampParseScratch;

namespace
{

constexpr std::int64_t MICROS_PER_SECOND = 1'000'000;

/** @brief Microseconds since the epoch of a wall-clock time read as UTC. */
std::int64_t Micros(int year, unsigned month, unsigned day, int hour, int minute, int second)
{
    const auto days =
        std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}};
    const auto total = std::chrono::duration_cast<std::chrono::microseconds>(days.time_since_epoch()) +
                       std::chrono::hours{hour} + std::chrono::minutes{minute} + std::chrono::seconds{second};
    return total.count();
}

/** @brief A time column over the given keys and formats. */
TimeColumnSpec MakeSpec(KeyIndex &keys, const std::vector<std::string> &keyNames, std::vector<std::string> formats)
{
    TimeColumnSpec spec;
    for (const std::string &name : keyNames)
    {
        spec.keyIds.push_back(keys.GetOrInsert(name));
    }
    for (std::string &format : formats)
    {
        spec.formats.emplace_back(std::move(format));
    }
    return spec;
}

struct PromotionState
{
    std::vector<TimeColumnState> columns;
    TimeZoneContext zone;
    std::chrono::system_clock::time_point now{std::chrono::seconds{Micros(2024, 6, 1, 0, 0, 0) / MICROS_PER_SECOND}};
    TimestampParseScratch scratch;

    explicit PromotionState(std::size_t count)
        : columns(count)
    {
    }
};

std::optional<std::int64_t> TimeOf(const LogLine &line, const KeyIndex &keys, std::string_view key)
{
    const LogValue value = loglib_test::ValueByName(line, keys, key);
    if (const auto *stamp = std::get_if<TimeStamp>(&value))
    {
        return stamp->time_since_epoch().count();
    }
    return std::nullopt;
}

} // namespace

TEST_CASE("PromoteLineTimestamps replaces the text of a time column with a timestamp", "[timestamp_promotion]")
{
    auto source = MemorySource("line\n");
    KeyIndex keys;
    const std::array<TimeColumnSpec, 1> specs{MakeSpec(keys, {"time"}, {"%F %T"})};
    PromotionState state(1);

    LogLine line = loglib_test::MakeLine(
        loglib_test::Fields{{"time", std::string("2024-05-01 12:30:45")}, {"msg", std::string("hi")}}, keys, *source, 0
    );
    CHECK(PromoteLineTimestamps(line, specs, state.columns, state.zone, state.now, state.scratch, {}));

    CHECK(TimeOf(line, keys, "time") == Micros(2024, 5, 1, 12, 30, 45));
    CHECK(std::get<std::string>(loglib_test::ValueByName(line, keys, "msg")) == "hi");
    REQUIRE(state.columns[0].lastValid.has_value());
    CHECK(specs[0].formats[state.columns[0].lastValid->formatIndex].Text() == "%F %T");
}

TEST_CASE("PromoteLineTimestamps leaves a line without a matching key or format alone", "[timestamp_promotion]")
{
    auto source = MemorySource("line\n");
    KeyIndex keys;
    const std::array<TimeColumnSpec, 1> specs{MakeSpec(keys, {"time"}, {"%F %T"})};
    PromotionState state(1);

    SECTION("no key")
    {
        LogLine line =
            loglib_test::MakeLine(loglib_test::Fields{{"other", std::string("2024-05-01 12:30:45")}}, keys, *source, 0);
        CHECK_FALSE(PromoteLineTimestamps(line, specs, state.columns, state.zone, state.now, state.scratch, {}));
        CHECK(std::holds_alternative<std::string>(loglib_test::ValueByName(line, keys, "other")));
    }
    SECTION("text that no format reads")
    {
        LogLine line = loglib_test::MakeLine(loglib_test::Fields{{"time", std::string("yesterday")}}, keys, *source, 0);
        CHECK_FALSE(PromoteLineTimestamps(line, specs, state.columns, state.zone, state.now, state.scratch, {}));
        CHECK(std::get<std::string>(loglib_test::ValueByName(line, keys, "time")) == "yesterday");
        CHECK_FALSE(state.columns[0].lastValid.has_value());
    }
    SECTION("a value that is not text")
    {
        LogLine line = loglib_test::MakeLine(loglib_test::Fields{{"time", static_cast<int64_t>(5)}}, keys, *source, 0);
        CHECK_FALSE(PromoteLineTimestamps(line, specs, state.columns, state.zone, state.now, state.scratch, {}));
        CHECK(std::get<int64_t>(loglib_test::ValueByName(line, keys, "time")) == 5);
    }
}

TEST_CASE("PromoteLineTimestamps tries the keys and the formats in order", "[timestamp_promotion]")
{
    auto source = MemorySource("line\n");
    KeyIndex keys;
    const std::array<TimeColumnSpec, 1> specs{MakeSpec(keys, {"ts", "time"}, {"%F %T", "%d/%m/%Y %T"})};
    PromotionState state(1);

    SECTION("the first key that is present wins")
    {
        LogLine line = loglib_test::MakeLine(
            loglib_test::Fields{
                {"ts", std::string("2024-05-01 01:00:00")},
                {"time", std::string("2024-05-02 02:00:00")},
            },
            keys,
            *source,
            0
        );
        REQUIRE(PromoteLineTimestamps(line, specs, state.columns, state.zone, state.now, state.scratch, {}));
        CHECK(TimeOf(line, keys, "ts") == Micros(2024, 5, 1, 1, 0, 0));
        CHECK(std::holds_alternative<std::string>(loglib_test::ValueByName(line, keys, "time")));
    }
    SECTION("the second key is used when the first is missing")
    {
        LogLine line =
            loglib_test::MakeLine(loglib_test::Fields{{"time", std::string("2024-05-02 02:00:00")}}, keys, *source, 0);
        REQUIRE(PromoteLineTimestamps(line, specs, state.columns, state.zone, state.now, state.scratch, {}));
        CHECK(TimeOf(line, keys, "time") == Micros(2024, 5, 2, 2, 0, 0));
    }
    SECTION("the second format is used when the first does not read the text")
    {
        LogLine line =
            loglib_test::MakeLine(loglib_test::Fields{{"ts", std::string("03/05/2024 03:00:00")}}, keys, *source, 0);
        REQUIRE(PromoteLineTimestamps(line, specs, state.columns, state.zone, state.now, state.scratch, {}));
        CHECK(TimeOf(line, keys, "ts") == Micros(2024, 5, 3, 3, 0, 0));
        REQUIRE(state.columns[0].lastValid.has_value());
        CHECK(specs[0].formats[state.columns[0].lastValid->formatIndex].Text() == "%d/%m/%Y %T");
    }
}

TEST_CASE("PromoteLineTimestamps reuses the last format and the last text", "[timestamp_promotion]")
{
    auto source = MemorySource("line\n");
    KeyIndex keys;
    const std::array<TimeColumnSpec, 1> specs{MakeSpec(keys, {"time"}, {"%d/%m/%Y %T", "%F %T"})};
    PromotionState state(1);

    LogLine first =
        loglib_test::MakeLine(loglib_test::Fields{{"time", std::string("2024-05-01 12:00:00")}}, keys, *source, 0);
    REQUIRE(PromoteLineTimestamps(first, specs, state.columns, state.zone, state.now, state.scratch, {}));
    REQUIRE(state.columns[0].lastValid.has_value());
    CHECK(specs[0].formats[state.columns[0].lastValid->formatIndex].Text() == "%F %T");
    CHECK(state.columns[0].bytesHit.valid);
    CHECK(state.columns[0].bytesHit.bytes == "2024-05-01 12:00:00");

    // The same text on the next line gives the same value from the remembered hit.
    LogLine same =
        loglib_test::MakeLine(loglib_test::Fields{{"time", std::string("2024-05-01 12:00:00")}}, keys, *source, 1);
    REQUIRE(PromoteLineTimestamps(same, specs, state.columns, state.zone, state.now, state.scratch, {}));
    CHECK(TimeOf(same, keys, "time") == Micros(2024, 5, 1, 12, 0, 0));

    // Different text is parsed again with the remembered format.
    LogLine next =
        loglib_test::MakeLine(loglib_test::Fields{{"time", std::string("2024-05-01 12:00:01")}}, keys, *source, 2);
    REQUIRE(PromoteLineTimestamps(next, specs, state.columns, state.zone, state.now, state.scratch, {}));
    CHECK(TimeOf(next, keys, "time") == Micros(2024, 5, 1, 12, 0, 1));
    CHECK(state.columns[0].bytesHit.bytes == "2024-05-01 12:00:01");
}

TEST_CASE("PromoteLineTimestamps converts every time column and reports any success", "[timestamp_promotion]")
{
    auto source = MemorySource("line\n");
    KeyIndex keys;
    const std::array<TimeColumnSpec, 2> specs{MakeSpec(keys, {"a"}, {"%F %T"}), MakeSpec(keys, {"b"}, {"%F %T"})};
    PromotionState state(2);

    LogLine line = loglib_test::MakeLine(
        loglib_test::Fields{{"a", std::string("2024-05-01 01:00:00")}, {"b", std::string("nonsense")}}, keys, *source, 0
    );
    CHECK(PromoteLineTimestamps(line, specs, state.columns, state.zone, state.now, state.scratch, {}));
    CHECK(TimeOf(line, keys, "a") == Micros(2024, 5, 1, 1, 0, 0));
    CHECK(std::get<std::string>(loglib_test::ValueByName(line, keys, "b")) == "nonsense");
    CHECK(state.columns[0].lastValid.has_value());
    CHECK_FALSE(state.columns[1].lastValid.has_value());
}

TEST_CASE("PromoteLineTimestamps reads a time without a zone in the column zone", "[timestamp_promotion]")
{
    InitializeTimezoneData();
    auto source = MemorySource("line\n");
    KeyIndex keys;
    std::array<TimeColumnSpec, 1> specs{MakeSpec(keys, {"time"}, {"%F %T"})};
    PromotionState state(1);
    state.zone = TimeZoneContext::Load(FindTestTzdata(), "Europe/Berlin");

    // Berlin is UTC+2 in May.
    LogLine summer =
        loglib_test::MakeLine(loglib_test::Fields{{"time", std::string("2024-05-01 12:00:00")}}, keys, *source, 0);
    REQUIRE(PromoteLineTimestamps(summer, specs, state.columns, state.zone, state.now, state.scratch, {}));
    CHECK(TimeOf(summer, keys, "time") == Micros(2024, 5, 1, 10, 0, 0));

    // Berlin is UTC+1 in January.
    LogLine winter =
        loglib_test::MakeLine(loglib_test::Fields{{"time", std::string("2024-01-15 12:00:00")}}, keys, *source, 1);
    REQUIRE(PromoteLineTimestamps(winter, specs, state.columns, state.zone, state.now, state.scratch, {}));
    CHECK(TimeOf(winter, keys, "time") == Micros(2024, 1, 15, 11, 0, 0));
}

TEST_CASE("PromoteLineTimestamps keeps an explicit offset and ignores the column zone", "[timestamp_promotion]")
{
    InitializeTimezoneData();
    auto source = MemorySource("line\n");
    KeyIndex keys;
    std::array<TimeColumnSpec, 1> specs{MakeSpec(keys, {"time"}, {"%FT%T%Ez"})};
    PromotionState state(1);
    state.zone = TimeZoneContext::Load(FindTestTzdata(), "America/New_York");

    LogLine line = loglib_test::MakeLine(
        loglib_test::Fields{{"time", std::string("2024-05-01T12:00:00+02:00")}}, keys, *source, 0
    );
    REQUIRE(PromoteLineTimestamps(line, specs, state.columns, state.zone, state.now, state.scratch, {}));
    CHECK(TimeOf(line, keys, "time") == Micros(2024, 5, 1, 10, 0, 0));
}

TEST_CASE("Moving now in a worker applies to configured and automatic keys alike", "[timestamp_promotion]")
{
    auto source = MemorySource("line\n");
    KeyIndex keys;
    const std::array<TimeColumnSpec, 1> specs{MakeSpec(keys, {"logged"}, {"%b %e %H:%M:%S"})};

    loglib::internal::AutomaticTimeKeys plan;
    plan.prototype.formats.emplace_back("%b %e %H:%M:%S");
    loglib::internal::WorkerScratch scratch;
    scratch.EnsureTimeColumnCapacity(specs.size());
    scratch.keyCache.autoTime.plan = &plan;
    scratch.keyCache.autoTime.Add(keys.GetOrInsert("ts"));
    scratch.now = std::chrono::sys_days{std::chrono::year{2024} / 6 / 15};

    const auto promote = [&](std::size_t lineId, const char *text) {
        LogLine line = loglib_test::MakeLine(
            loglib_test::Fields{{"logged", std::string(text)}, {"ts", std::string(text)}}, keys, *source, lineId
        );
        scratch.PromoteTimestamps(line, specs, {});
        return std::pair{TimeOf(line, keys, "logged"), TimeOf(line, keys, "ts")};
    };

    const auto before = promote(0, "Jan 10 08:00:00");
    CHECK(before.first == Micros(2024, 1, 10, 8, 0, 0));
    CHECK(before.second == Micros(2024, 1, 10, 8, 0, 0));

    // After New Year: one assignment moves every column.
    scratch.now = std::chrono::sys_days{std::chrono::year{2025} / 1 / 12};
    const auto after = promote(1, "Jan 11 08:00:00");
    CHECK(after.first == Micros(2025, 1, 11, 8, 0, 0));
    CHECK(after.second == Micros(2025, 1, 11, 8, 0, 0));
}
