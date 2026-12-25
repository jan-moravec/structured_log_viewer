#include <loglib_test/time_zones.hpp>

#include <loglib/time/internal/timestamp_parsing.hpp>
#include <loglib/time/time_input.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <catch2/catch_all.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

using namespace loglib;
using namespace loglib_test;

using loglib::internal::FormatHasZoneSpecifier;

namespace
{

constexpr std::int64_t REFERENCE_NOW_MICROS = 1'700'000'000'000'000LL;

[[nodiscard]] inline std::chrono::system_clock::time_point InputNow() noexcept
{
    return std::chrono::system_clock::time_point{std::chrono::microseconds{REFERENCE_NOW_MICROS}};
}

} // namespace

TEST_CASE("Relative -Nh and -Nm shortcuts count back from now", "[time_input]")
{
    const std::vector<std::string> noFormats;

    const auto oneHourAgo = ParseTimeInput("-1h", noFormats, InputNow());
    REQUIRE(oneHourAgo.has_value());
    CHECK(oneHourAgo->microseconds == REFERENCE_NOW_MICROS - (3600LL * 1'000'000LL));
    CHECK_FALSE(oneHourAgo->isNaive);

    const auto thirtyMinAgo = ParseTimeInput("-30m", noFormats, InputNow());
    REQUIRE(thirtyMinAgo.has_value());
    CHECK(thirtyMinAgo->microseconds == REFERENCE_NOW_MICROS - (30LL * 60LL * 1'000'000LL));
    CHECK_FALSE(thirtyMinAgo->isNaive);
}

TEST_CASE("The word now means the reference time", "[time_input]")
{
    const std::vector<std::string> noFormats;

    for (const char *text : {"now", "NOW", "  Now "})
    {
        const auto parsed = ParseTimeInput(text, noFormats, InputNow());
        REQUIRE(parsed.has_value());
        CHECK(parsed->microseconds == REFERENCE_NOW_MICROS);
        CHECK_FALSE(parsed->isNaive);
    }
    CHECK_FALSE(ParseTimeInput("nowish", noFormats, InputNow()).has_value());
}

TEST_CASE("A relative +N or a bare N means units ago", "[time_input]")
{
    const std::vector<std::string> noFormats;

    const auto plusOneHour = ParseTimeInput("+1h", noFormats, InputNow());
    REQUIRE(plusOneHour.has_value());
    CHECK(plusOneHour->microseconds == REFERENCE_NOW_MICROS - (3600LL * 1'000'000LL));
    CHECK_FALSE(plusOneHour->isNaive);

    const auto bareOneHour = ParseTimeInput("1h", noFormats, InputNow());
    REQUIRE(bareOneHour.has_value());
    CHECK(bareOneHour->microseconds == REFERENCE_NOW_MICROS - (3600LL * 1'000'000LL));
}

TEST_CASE("Relative shortcuts tolerate whitespace and case", "[time_input]")
{
    const std::vector<std::string> noFormats;
    const auto capitalH = ParseTimeInput("- 2 H", noFormats, InputNow());
    REQUIRE(capitalH.has_value());
    CHECK(capitalH->microseconds == REFERENCE_NOW_MICROS - (2LL * 3600LL * 1'000'000LL));

    const auto padded = ParseTimeInput("  + 3 m  ", noFormats, InputNow());
    REQUIRE(padded.has_value());
    CHECK(padded->microseconds == REFERENCE_NOW_MICROS - (3LL * 60LL * 1'000'000LL));
}

TEST_CASE("A relative shortcut that overflows is rejected", "[time_input]")
{
    const std::vector<std::string> noFormats;

    CHECK_FALSE(ParseTimeInput("-10000000000000000000h", noFormats, InputNow()).has_value());

    const auto hourCap = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() / (3600LL * 1'000'000LL));
    CHECK_FALSE(ParseTimeInput(std::to_string(hourCap + 1) + "h", noFormats, InputNow()).has_value());
    CHECK(ParseTimeInput(std::to_string(hourCap) + "h", noFormats, InputNow()).has_value());

    const auto minuteCap = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max() / (60LL * 1'000'000LL));
    CHECK_FALSE(ParseTimeInput(std::to_string(minuteCap + 1) + "m", noFormats, InputNow()).has_value());
    CHECK(ParseTimeInput(std::to_string(minuteCap) + "m", noFormats, InputNow()).has_value());
}

TEST_CASE("The parse formats of a column are tried before the ISO 8601 forms", "[time_input]")
{
    const std::vector<std::string> columnFormats{"%Y/%m/%d %H:%M:%S"};
    const auto parsed = ParseTimeInput("2024/04/28 12:34:56", columnFormats, InputNow());
    REQUIRE(parsed.has_value());
    CHECK(parsed->microseconds > 0);
    CHECK(parsed->isNaive);

    const auto isoT = ParseTimeInput("2024-04-28T12:34:56", {}, InputNow());
    REQUIRE(isoT.has_value());
    CHECK(isoT->isNaive);

    const auto isoSpace = ParseTimeInput("2024-04-28 12:34:56", {}, InputNow());
    REQUIRE(isoSpace.has_value());
    CHECK(isoT->microseconds == isoSpace->microseconds);
}

TEST_CASE("An ISO time may leave out the seconds or the whole time", "[time_input]")
{
    const auto microseconds = [](const char *text) {
        CAPTURE(text);
        const auto parsed = ParseTimeInput(text, {}, InputNow());
        REQUIRE(parsed.has_value());
        CHECK(parsed->isNaive);
        return parsed->microseconds;
    };
    CHECK(microseconds("2024-04-28T12:34") == microseconds("2024-04-28T12:34:00"));
    CHECK(microseconds("2024-04-28 12:34") == microseconds("2024-04-28T12:34:00"));
    CHECK(microseconds("2024-04-28") == microseconds("2024-04-28T00:00:00"));

    for (const char *text : {"2024-04", "2024-13-01", "2024-04-28T", "2024-04-28T12", "2024-04-28 12:34 later"})
    {
        CAPTURE(text);
        CHECK_FALSE(ParseTimeInput(text, {}, InputNow()).has_value());
    }
}

TEST_CASE("A time read with a zoned format is not naive", "[time_input]")
{
    const std::vector<std::string> zonedFormats{"%FT%T%Ez"};
    const auto zoned = ParseTimeInput("2024-04-28T12:34:56+02:00", zonedFormats, InputNow());
    REQUIRE(zoned.has_value());
    CHECK_FALSE(zoned->isNaive);
}

TEST_CASE("A time with a trailing Z is not naive", "[time_input]")
{
    const std::vector<std::string> isoFormats{"%FT%T%Ez", "%F %T%Ez", "%FT%T", "%F %T"};
    const auto utc = ParseTimeInput("2024-04-28T12:34:56Z", isoFormats, InputNow());
    REQUIRE(utc.has_value());
    CHECK_FALSE(utc->isNaive);

    const auto offset = ParseTimeInput("2024-04-28T12:34:56+00:00", isoFormats, InputNow());
    REQUIRE(offset.has_value());
    CHECK(utc->microseconds == offset->microseconds);

    const auto fractional = ParseTimeInput("2024-04-28 12:34:56.5Z", {}, InputNow());
    REQUIRE(fractional.has_value());
    CHECK_FALSE(fractional->isNaive);

    const auto naive = ParseTimeInput("2024-04-28T12:34:56", isoFormats, InputNow());
    REQUIRE(naive.has_value());
    CHECK(naive->isNaive);
    CHECK(naive->microseconds == utc->microseconds);
}

TEST_CASE("Empty and unreadable input is rejected", "[time_input]")
{
    CHECK_FALSE(ParseTimeInput("", {}, InputNow()).has_value());
    CHECK_FALSE(ParseTimeInput("   ", {}, InputNow()).has_value());
    CHECK_FALSE(ParseTimeInput("not a timestamp", {}, InputNow()).has_value());
    CHECK_FALSE(ParseTimeInput("-1x", {}, InputNow()).has_value());
    CHECK_FALSE(ParseTimeInput("--1h", {}, InputNow()).has_value());
}

TEST_CASE("FormatHasZoneSpecifier finds the zone specifiers and skips escaped percent signs", "[time_input]")
{
    CHECK_FALSE(FormatHasZoneSpecifier("%FT%T"));
    CHECK_FALSE(FormatHasZoneSpecifier("%F %T"));
    CHECK_FALSE(FormatHasZoneSpecifier("100%% done"));
    CHECK(FormatHasZoneSpecifier("%z"));
    CHECK(FormatHasZoneSpecifier("%Z"));
    CHECK(FormatHasZoneSpecifier("%Ez"));
    CHECK(FormatHasZoneSpecifier("%Oz"));
    CHECK(FormatHasZoneSpecifier("%FT%T%Ez"));
    CHECK(FormatHasZoneSpecifier("%E%z"));
}

TEST_CASE("A naive time converted with LocalToUtc stays within 14 hours", "[time_input]")
{
    InitializeTimezoneData();

    const auto naiveParse = ParseTimeInput("2024-04-28T12:00:00", {}, InputNow());
    REQUIRE(naiveParse.has_value());
    CHECK(naiveParse->isNaive);

    const std::int64_t shifted = TestTimeZone().LocalToUtc(naiveParse->microseconds);
    const std::int64_t delta = shifted - naiveParse->microseconds;
    constexpr std::int64_t MAX_TZ_OFFSET_MICROS = 14LL * 3600LL * 1'000'000LL;
    CHECK(std::llabs(delta) <= MAX_TZ_OFFSET_MICROS);

    const std::vector<std::string> zonedFormats{"%FT%T%Ez"};
    const auto zonedParse = ParseTimeInput("2024-04-28T12:00:00+00:00", zonedFormats, InputNow());
    REQUIRE(zonedParse.has_value());
    CHECK_FALSE(zonedParse->isNaive);
}

TEST_CASE("ParseTimeInput leaves a naive time unshifted", "[time_input]")
{
    InitializeTimezoneData();

    const auto naive = ParseTimeInput("2024-04-28T12:00:00", {}, InputNow());
    REQUIRE(naive.has_value());
    CHECK(naive->isNaive);
    CHECK(ParseTimeInput("2024-04-28T12:00:00", {}, InputNow())->microseconds == naive->microseconds);
    (void)TestTimeZone().LocalToUtc(naive->microseconds);
}

TEST_CASE("A relative time needs a unit, nothing after it and a count that fits", "[time_input]")
{
    const std::vector<std::string> noFormats;
    for (const std::string_view text : {"-5", "-h", "-5d", "-5h later", "-99999999999999999999h", "-9999999999999h"})
    {
        CAPTURE(text);
        CHECK_FALSE(ParseTimeInput(text, noFormats, InputNow()).has_value());
    }
}
