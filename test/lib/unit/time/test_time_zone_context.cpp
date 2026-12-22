#include <loglib_test/time_zones.hpp>

#include <loglib/config/column.hpp>
#include <loglib/core/error.hpp>
#include <loglib/time/time_input.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>
#include <date/tz.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <regex>
#include <string>

using namespace loglib;
using namespace loglib_test;

TEST_CASE("TimeZoneContext::Load throws only the documented exceptions", "[time_zone_context]")
{
    const test_common::TempDir dir("documented_exceptions_tz");
    CHECK_THROWS_AS(TimeZoneContext::Load(dir.Path() / "missing"), IoError);
    CHECK_THROWS_MATCHES(
        TimeZoneContext::Load(FindTestTzdata(), "Not/ARealZone"),
        FormatError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("timezone 'Not/ARealZone' is unavailable"))
    );
}

TEST_CASE("TimeZoneContext::Load accepts one tzdata folder for the whole process", "[time_zone_context]")
{
    InitializeTimezoneData();
    const test_common::TempDir otherFolder("documented_exceptions_other_tzdata");

    // A second, different folder is an error, whichever zone is asked for.
    CHECK_THROWS_MATCHES(
        TimeZoneContext::Load(otherFolder.Path()),
        FormatError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("is already loaded from"))
    );
    CHECK_THROWS_MATCHES(
        TimeZoneContext::Load(otherFolder.Path(), "Europe/Berlin"),
        FormatError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("is already loaded from"))
    );

    // The same folder again, for another zone, works.
    const TimeZoneContext tokyo = TimeZoneContext::Load(FindTestTzdata(), "Asia/Tokyo");
    CHECK(tokyo.IanaName() == "Asia/Tokyo");
}

TEST_CASE("TimeZoneContext::Load accepts the staged tzdata directory", "[time_zone_context]")
{
    InitializeTimezoneData();
    CHECK_FALSE(TestTimeZone().IanaName().empty());
}

TEST_CASE("TimeZoneContext::UtcToLocal adds the offset of the zone", "[time_zone_context]")
{
    InitializeTimezoneData();

    static const auto *tz = date::current_zone();

    const std::vector<int64_t> testMicroseconds = {
        0,                   // Epoch start time
        -3600LL * 1000000LL, // 1969-12-31 23:00:00 UTC
        1672574400000000LL,  // 2023-01-01 12:00:00 UTC
    };

    for (const auto &microseconds : testMicroseconds)
    {
        const std::chrono::time_point<std::chrono::system_clock, std::chrono::microseconds> testTime{
            std::chrono::microseconds{microseconds}
        };
        const auto info = tz->get_info(testTime);
        const int64_t expectedOffset = std::chrono::duration_cast<std::chrono::microseconds>(info.offset).count();

        CHECK(TestTimeZone().UtcToLocal(microseconds) == microseconds + expectedOffset);
    }
}

TEST_CASE("TimeZoneContext::LocalToUtc undoes UtcToLocal outside daylight saving changes", "[time_zone_context]")
{
    const TimeZoneContext berlin = TimeZoneContext::Load(FindTestTzdata(), "Europe/Berlin");

    // Midday in January and in July, far from the changes in March and October.
    const std::vector<int64_t> utcMicroseconds = {
        1672574400000000LL, // 2023-01-01 12:00:00 UTC
        1688212800000000LL, // 2023-07-01 12:00:00 UTC
        0,
        -3600000000LL,
    };

    for (const int64_t utc : utcMicroseconds)
    {
        INFO("utc=" << utc);
        CHECK(berlin.UtcToLocal(utc) != utc);
        CHECK(berlin.LocalToUtc(berlin.UtcToLocal(utc)) == utc);
    }
    CHECK(TimeZoneContext{}.UtcToLocal(1672574400000000LL) == 1672574400000000LL);
}

TEST_CASE("TimeZoneContext::LocalToUtc handles DST transitions", "[time_zone_context]")
{
    InitializeTimezoneData();
    const auto berlin = TimeZoneContext::Load(FindTestTzdata(), "Europe/Berlin");
    CHECK(berlin.IanaName() == "Europe/Berlin");

    // In Berlin in 2024 the clocks went from 02:00 to 03:00 on 31 March, so 02:30 did not exist, and back from 03:00 to
    // 02:00 on 27 October, so 02:30 happened twice.
    const auto naiveLocalMicros = [](int year, unsigned month, unsigned day, int hour, int minute, int second) {
        const auto ymd = date::year{year} / date::month{month} / date::day{day};
        const auto sysDays = date::sys_days{ymd};
        const auto wallClock =
            sysDays + std::chrono::hours{hour} + std::chrono::minutes{minute} + std::chrono::seconds{second};
        return std::chrono::duration_cast<std::chrono::microseconds>(wallClock.time_since_epoch()).count();
    };

    SECTION("Ordinary hour round-trips through the zone offset")
    {
        // 2024-04-01 12:00 Berlin (CEST +02:00) -> 10:00 UTC.
        const int64_t localMicros = naiveLocalMicros(2024, 4, 1, 12, 0, 0);
        const int64_t expectedUtcMicros = naiveLocalMicros(2024, 4, 1, 10, 0, 0);
        const int64_t got = berlin.LocalToUtc(localMicros);
        CHECK(got == expectedUtcMicros);
    }

    SECTION("Fall-back ambiguous hour resolves to the earlier candidate")
    {
        // Of the two instants the earlier one is taken, in summer time, which is 00:30 UTC.
        const int64_t localMicros = naiveLocalMicros(2024, 10, 27, 2, 30, 0);
        const int64_t earlierUtcMicros = naiveLocalMicros(2024, 10, 27, 0, 30, 0);
        const int64_t got = berlin.LocalToUtc(localMicros);
        CHECK(got == earlierUtcMicros);
    }

    SECTION("Spring-forward gap hour snaps to the transition boundary")
    {
        // A time that does not exist gives the instant at which the clocks jumped, 01:00 UTC, and no error. The exact
        // value is checked so that a change in the date library shows.
        const int64_t localMicros = naiveLocalMicros(2024, 3, 31, 2, 30, 0);
        const int64_t transitionBoundaryUtc = naiveLocalMicros(2024, 3, 31, 1, 0, 0);
        const int64_t got = berlin.LocalToUtc(localMicros);
        CHECK(got == transitionBoundaryUtc);
    }

    SECTION("UTC context passes the value through unchanged")
    {
        const int64_t localMicros = naiveLocalMicros(2024, 4, 1, 12, 0, 0);
        const int64_t got = TimeZoneContext{}.LocalToUtc(localMicros);
        CHECK(got == localMicros);
    }

    SECTION("Far-future / far-past instants degrade gracefully")
    {
        // Far past the last change that the time zone data lists. If the conversion throws, the value stays unshifted,
        // and either way the shift is within 14 hours.
        const int64_t farFutureMicros = naiveLocalMicros(9999, 12, 31, 23, 59, 59);
        const int64_t gotFuture = berlin.LocalToUtc(farFutureMicros);
        constexpr int64_t MAX_ZONE_OFFSET_MICROS = 14LL * 3600LL * 1'000'000LL;
        CHECK(std::llabs(gotFuture - farFutureMicros) <= MAX_ZONE_OFFSET_MICROS);
    }
}

TEST_CASE("TimeZoneContext::LocalToUtc gives time stamps for DST transitions", "[time_zone_context]")
{
    InitializeTimezoneData();
    const auto berlin = TimeZoneContext::Load(FindTestTzdata(), "Europe/Berlin");
    CHECK(berlin.IanaName() == "Europe/Berlin");

    const auto naiveLocalMicros = [](int year, unsigned month, unsigned day, int hour, int minute, int second) {
        const auto ymd = date::year{year} / date::month{month} / date::day{day};
        const auto sysDays = date::sys_days{ymd};
        const auto wallClock =
            sysDays + std::chrono::hours{hour} + std::chrono::minutes{minute} + std::chrono::seconds{second};
        return std::chrono::duration_cast<std::chrono::microseconds>(wallClock.time_since_epoch()).count();
    };
    const auto berlinUtc = [&](int year, unsigned month, unsigned day, int hour, int minute, int second) {
        return TimeStamp{
            std::chrono::microseconds{berlin.LocalToUtc(naiveLocalMicros(year, month, day, hour, minute, second))}
        };
    };
    const auto utcStamp = [&](int year, unsigned month, unsigned day, int hour, int minute, int second) {
        return TimeStamp{std::chrono::microseconds{naiveLocalMicros(year, month, day, hour, minute, second)}};
    };

    SECTION("Ordinary hour round-trips through the zone offset")
    {
        const TimeStamp got = berlinUtc(2024, 4, 1, 12, 0, 0);
        CHECK(got == utcStamp(2024, 4, 1, 10, 0, 0));
    }

    SECTION("Fall-back ambiguous hour resolves to the earlier candidate")
    {
        CHECK_NOTHROW(berlinUtc(2024, 10, 27, 2, 30, 0));
        const TimeStamp got = berlinUtc(2024, 10, 27, 2, 30, 0);
        CHECK(got == utcStamp(2024, 10, 27, 0, 30, 0));
    }

    SECTION("Spring-forward gap hour snaps to the transition boundary")
    {
        CHECK_NOTHROW(berlinUtc(2024, 3, 31, 2, 30, 0));
        const TimeStamp got = berlinUtc(2024, 3, 31, 2, 30, 0);
        CHECK(got == utcStamp(2024, 3, 31, 1, 0, 0));
    }

    SECTION("UTC context passes the value through unchanged")
    {
        const int64_t localMicros = naiveLocalMicros(2024, 4, 1, 12, 0, 0);
        CHECK(TimeZoneContext{}.LocalToUtc(localMicros) == localMicros);
    }
}

TEST_CASE("TimeZoneContext::Format writes local time with the default format", "[time_zone_context]")
{
    InitializeTimezoneData();

    // 2023-05-15 10:30:45 UTC.
    const int64_t testMicroseconds = 1684146645000000;

    std::string formattedDate =
        TestTimeZone().Format(TimeStamp{std::chrono::microseconds{testMicroseconds}}, DEFAULT_TIME_PRINT_FORMAT);

    const std::regex dateTimePattern(R"(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}.000)");
    CHECK(std::regex_match(formattedDate, dateTimePattern));

    static const auto *tz = date::current_zone();
    const std::chrono::time_point<std::chrono::system_clock, std::chrono::microseconds> utcTime{
        std::chrono::microseconds{testMicroseconds}
    };
    const date::zoned_time localTime{tz, std::chrono::round<std::chrono::milliseconds>(utcTime)};
    std::string expectedDate = date::format("%F %T", localTime);

    CHECK(formattedDate == expectedDate);
}

TEST_CASE("OffsetWindowAt agrees with LocalToUtc across a year", "[time_zone_context]")
{
    const auto berlin = TimeZoneContext::Load(FindTestTzdata(), "Europe/Berlin");
    constexpr std::int64_t HALF_HOUR_US = 1'800'000'000;
    constexpr std::int64_t START_US = 1'704'067'200'000'000; // 2024-01-01T00:00:00
    constexpr int STEPS = 2 * 24 * 366;

    int inWindow = 0;
    for (int step = 0; step < STEPS; ++step)
    {
        const std::int64_t local = START_US + (step * HALF_HOUR_US);
        const LocalOffsetWindow window = berlin.OffsetWindowAt(local);
        if (window.Contains(local))
        {
            ++inWindow;
            INFO("local " << local);
            REQUIRE(local - window.utcOffset == berlin.LocalToUtc(local));
        }
    }
    CHECK(inWindow > STEPS / 2);

    // 2024-03-31T02:30:00 does not exist in Berlin; 2024-10-27T02:30:00 happens twice.
    constexpr std::int64_t GAP_US = 1'711'852'200'000'000;
    constexpr std::int64_t FOLD_US = 1'729'996'200'000'000;
    CHECK_FALSE(berlin.OffsetWindowAt(GAP_US).Contains(GAP_US));
    CHECK_FALSE(berlin.OffsetWindowAt(FOLD_US).Contains(FOLD_US));

    const TimeZoneContext utc;
    CHECK(utc.OffsetWindowAt(START_US).Contains(START_US));
    CHECK(utc.OffsetWindowAt(START_US).utcOffset == 0);
}

TEST_CASE("A default time zone context is UTC", "[time_zone_context]")
{
    const TimeZoneContext utc;
    constexpr std::int64_t INSTANT = 1'767'225'600'000'000;

    CHECK(utc.IsUtc());
    CHECK(utc.LocalToUtc(INSTANT) == INSTANT);
    CHECK(utc.UtcToLocal(INSTANT) == INSTANT);

    const LocalOffsetWindow window = utc.OffsetWindowAt(INSTANT);
    CHECK(window.Contains(INSTANT));
    CHECK(window.utcOffset == 0);

    const auto span = utc.ZoneSpanAt(INSTANT);
    REQUIRE(span.has_value());
    CHECK(span->offsetSeconds == 0);
    CHECK(span->abbreviation == "UTC");
    CHECK(utc.Format(TimeStamp{std::chrono::microseconds{INSTANT}}, "%F %H:%M %Z %z") == "2026-01-01 00:00 UTC +0000");
}
