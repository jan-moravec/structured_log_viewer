#include <loglib/config/column.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/time/internal/generic_timestamp_parsing.hpp>
#include <loglib/time/internal/timestamp_parsing.hpp>
#include <loglib_test/log_value_helpers.hpp>
#include <loglib_test/time_zones.hpp>

#include <catch2/catch_all.hpp>
#include <date/date.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <random>
#include <regex>
#include <string>
#include <string_view>
#include <vector>

using namespace loglib_test;
using namespace loglib;
using namespace loglib::internal;

namespace
{

std::chrono::system_clock::time_point ReferenceTime()
{
    using namespace std::chrono;
    return system_clock::time_point{sys_days{year{2024} / June / 15}};
}

/** The result of one parse: whether it succeeded, and the time if it did. */
struct Outcome
{
    bool parsed = false;
    std::int64_t micros = 0;

    bool operator==(const Outcome &) const = default;
};

Outcome ParseCompiled(const TimestampFormat &format, std::string_view text)
{
    TimestampParseScratch scratch;
    TimeStamp out{};
    const bool parsed = format.Parse(text, scratch, ReferenceTime(), out);
    return Outcome{.parsed = parsed, .micros = parsed ? out.time_since_epoch().count() : 0};
}

Outcome ParseWithDateLibrary(const std::string &format, std::string_view text)
{
    TimestampParseScratch scratch;
    TimeStamp out{};
    const bool parsed = TryParseGenericTimestamp(text, format, scratch, out);
    return Outcome{.parsed = parsed, .micros = parsed ? out.time_since_epoch().count() : 0};
}

/** Writes a time with a date::format format, as a program that writes a log would. */
std::string FormatTimestampForTest(TimeStamp value, const std::string &format)
{
    return date::format(format.c_str(), value);
}

/** Checks that the compiled format and date::parse agree on the text. */
void CheckAgrees(const std::string &formatText, std::string_view text)
{
    const TimestampFormat format(formatText);
    REQUIRE(format.Kind() == TimestampFormatKind::Compiled);
    const Outcome compiled = ParseCompiled(format, text);
    const Outcome reference = ParseWithDateLibrary(formatText, text);
    INFO("format '" << formatText << "', text '" << text << "'");
    CHECK(compiled.parsed == reference.parsed);
    CHECK(compiled.micros == reference.micros);
}

} // namespace

TEST_CASE("A compiled format reads the same as date::parse on edge cases", "[timestamp_parsing]")
{
    struct Case
    {
        std::string format;
        std::vector<std::string_view> texts;
    };
    const std::vector<Case> cases = {
        {
            .format = "%Y-%m-%dT%H:%M:%S",
            .texts =
                {
                    "2024-05-01T12:30:45",
                    "2024-5-1T1:2:3",
                    "2024-05-01T12:30:45.5",
                    "2024-05-01T12:30:45.123456",
                    "2024-05-01T12:30:45.1234567",
                    "2024-05-01T12:30:45.",
                    "2024-05-01T12:30:.5",
                    "2024-05-01T12:30:60",
                    "2024-05-01T24:00:00",
                    "2024-05-01T12:60:00",
                    "2024-02-30T12:00:00",
                    "2024-02-29T12:00:00",
                    "2023-02-29T12:00:00",
                    "-123-05-01T12:30:45",
                    "+202-05-01T12:30:45",
                    "02024-05-01T12:30:45",
                    "2024-05-01T12:30:45Z",
                    "2024-05-01T12:30:4",
                    "2024-05-01T12:30",
                    "",
                    "2024-13-01T00:00:00",
                    "2024-00-01T00:00:00",
                    "2024-05-00T00:00:00",
                    "2024-05-01T12:30:045",
                    "2024-05-01T12:30:45.1.2",
                },
        },
        {
            .format = "%Y-%m-%d %T",
            .texts =
                {
                    "2024-05-01 12:30:45",
                    "2024-05-01  12:30:45",
                    "2024-05-0112:30:45",
                    "2024-05-01\t12:30:45",
                    "2024-05-01 12:30:45 ",
                    "2024-05-01 12:30:45.123456789",
                },
        },
        {
            .format = "%d/%b/%Y:%H:%M:%S %z",
            .texts =
                {
                    "10/Oct/2000:13:55:36 -0700",
                    "10/Oct/2000:13:55:36 +0000",
                    "10/Oct/2000:13:55:36 +05",
                    "10/Oct/2000:13:55:36 0530",
                    "10/Oct/2000:13:55:36 -07:00",
                    "10/Oct/2000:13:55:36 -070",
                    "10/Oct/2000:13:55:36 +9999",
                    "10/Oct/2000:13:55:36",
                    "10/oct/2000:13:55:36 -0700",
                    "10/October/2000:13:55:36 -0700",
                    "10/Okt/2000:13:55:36 -0700",
                    "10/1/2000:13:55:36 -0700",
                    "1/Oct/2000:13:55:36 -0700",
                    "10/Oct/2000:13:55:36 -0700 ",
                },
        },
        {
            .format = "%Y-%m-%dT%H:%M:%S%Ez",
            .texts =
                {
                    "2024-05-01T12:30:45+05:30",
                    "2024-05-01T12:30:45+5:30",
                    "2024-05-01T12:30:45+05",
                    "2024-05-01T12:30:45+0530",
                    "2024-05-01T12:30:45-00:00",
                    "2024-05-01T12:30:45+05:3",
                    "2024-05-01T12:30:45.999999-11:59",
                    "2024-05-01T12:30:45Z",
                },
        },
        {
            .format = "%a %b %d %H:%M:%S %Y",
            .texts =
                {
                    "Sun Mar 01 00:00:00 2026",
                    "Sun Mar 01 00:00:00.057 2026",
                    "Mon Mar 01 00:00:00 2026",
                    "Sun Mar  1 00:00:00 2026",
                    "Sun Mar 1 00:00:00 2026",
                    "Sunday Mar 01 00:00:00 2026",
                    "sun Mar 01 00:00:00 2026",
                    "Sun Mar 01 00:00:00 26",
                    "5un Mar 01 00:00:00 2026",
                },
        },
        {
            .format = "%e %B %Y %T %Z",
            .texts =
                {
                    " 1 Mar 2026 07:08:09 UTC",
                    "1 Mar 2026 07:08:09 Europe/Prague",
                    "1 Mar 2026 07:08:09 ",
                    "1 Mar 2026 07:08:09 +05",
                    "1 Mar 2026 07:08:09 UTC!",
                    "1 March 2026 07:08:09 UTC",
                },
        },
        {
            .format = "[%Y.%m.%d %H%M%S]",
            .texts =
                {
                    "[2024.05.01 123045]",
                    "[2024.05.01 12304]",
                    "[2024.5.1 1230]",
                    "[2024.05.01 123045.5]",
                    "[2024.05.1234567 123045]",
                },
        },
        {
            .format = "%Y%m%d %%%H",
            .texts = {
                "20240501 %12",
                "2024051 %12",
                "20240501 12",
                "20240501 %%12",
            },
        },
    };

    for (const Case &testCase : cases)
    {
        for (const std::string_view text : testCase.texts)
        {
            CheckAgrees(testCase.format, text);
        }
    }
}

TEST_CASE("A compiled format ends at a null character, as date::parse does", "[timestamp_parsing]")
{
    // date::parse takes the format as a C string, so whatever follows a null character is not part of it.
    const std::string format("%F\0\0 %H", 7);
    CheckAgrees(format, "08-2-2");
    CheckAgrees(format, "2024-05-01 12");
}

TEST_CASE("A compiled format reads the same as date::parse on random text", "[timestamp_parsing]")
{
    const std::vector<std::string> formats = {
        "%Y-%m-%dT%H:%M:%S",
        "%Y-%m-%d %H:%M:%S%z",
        "%Y-%m-%dT%H:%M:%S%Ez",
        "%d/%b/%Y:%H:%M:%S %z",
        "%a %b %d %H:%M:%S %Y",
        "%e %b %Y %T %Z",
        "%Y%m%d%H%M%S",
        "%m.%d.%Y %H:%M",
    };
    // Characters that the formats above use, so a mutation often still nearly matches.
    constexpr std::string_view ALPHABET = "0123456789 -+:./%TZabeMnOrSuJ\t";

    // A fixed seed keeps a failure reproducible.
    std::mt19937 random(20261110U); // NOLINT(cert-msc32-c,cert-msc51-cpp,bugprone-random-generator-seed)
    const auto pick = [&random](std::size_t count) {
        return std::uniform_int_distribution<std::size_t>(0, count - 1)(random);
    };

    for (const std::string &formatText : formats)
    {
        const TimestampFormat format(formatText);
        REQUIRE(format.Kind() == TimestampFormatKind::Compiled);
        for (int i = 0; i < 4000; ++i)
        {
            // Start from a valid value written with the format, then change a few characters.
            const auto seconds = std::chrono::seconds{static_cast<std::int64_t>(pick(4'000'000'000U))};
            const auto micros = std::chrono::microseconds{static_cast<std::int64_t>(pick(1'000'000U))};
            const TimeStamp value{std::chrono::duration_cast<std::chrono::microseconds>(seconds) + micros};
            std::string text = FormatTimestampForTest(value, formatText);
            const std::size_t mutations = pick(4);
            for (std::size_t m = 0; m < mutations && !text.empty(); ++m)
            {
                const std::size_t at = pick(text.size());
                switch (pick(3))
                {
                case 0:
                    text[at] = ALPHABET[pick(ALPHABET.size())];
                    break;
                case 1:
                    text.insert(at, 1, ALPHABET[pick(ALPHABET.size())]);
                    break;
                default:
                    text.erase(at, 1);
                    break;
                }
            }

            const Outcome compiled = ParseCompiled(format, text);
            const Outcome reference = ParseWithDateLibrary(formatText, text);
            if (compiled != reference)
            {
                INFO("format '" << formatText << "', text '" << text << "'");
                CHECK(compiled.parsed == reference.parsed);
                CHECK(compiled.micros == reference.micros);
            }
        }
    }
}

TEST_CASE("TimestampFormat picks the parser for a format", "[timestamp_parsing]")
{
    const auto kind = [](std::string format) { return TimestampFormat(std::move(format)).Kind(); };
    CHECK(kind("%FT%T") == TimestampFormatKind::Iso8601T);
    CHECK(kind("%F %T") == TimestampFormatKind::Iso8601Space);
    CHECK(kind("%FT%T%Ez") == TimestampFormatKind::Iso8601TOffset);
    CHECK(kind("%F %T%Ez") == TimestampFormatKind::Iso8601SpaceOffset);
    CHECK(kind(" %FT%T") == TimestampFormatKind::Compiled);
    CHECK(kind("%FT%T ") == TimestampFormatKind::Compiled);
    CHECK(kind("%Y-%m-%dT%H:%M:%S") == TimestampFormatKind::Compiled);
    CHECK(kind("%d/%b/%Y:%H:%M:%S %z") == TimestampFormatKind::Compiled);
    CHECK(kind("%a %b %d %H:%M:%S %Y") == TimestampFormatKind::Compiled);
    // No date, a field given twice, a field width and an unsupported specifier all go to date::parse.
    CHECK(kind("") == TimestampFormatKind::Generic);
    CHECK(kind("%H:%M:%S") == TimestampFormatKind::Generic);
    CHECK(kind("%F %Y") == TimestampFormatKind::Generic);
    CHECK(kind("%F %4H") == TimestampFormatKind::Generic);
    CHECK(kind("%D %T") == TimestampFormatKind::Generic);
    // A width that date::parse cannot read safely never matches.
    CHECK(kind("%F %0S") == TimestampFormatKind::Rejected);
    CHECK(kind("%F %99S") == TimestampFormatKind::Rejected);
}

TEST_CASE("TryParseIsoTimestamp accepts valid inputs", "[timestamp_parsing]")
{
    const TimeStamp expectedNoFraction{std::chrono::microseconds{1745584496000000}};
    const TimeStamp expectedMs{std::chrono::microseconds{1745584496123000}};
    const TimeStamp expectedUs{std::chrono::microseconds{1745584496123456}};

    SECTION("%FT%T no fractional seconds")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56", 'T', out));
        CHECK(out == expectedNoFraction);
    }

    SECTION("%FT%T with millisecond fraction")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56.123", 'T', out));
        CHECK(out == expectedMs);
    }

    SECTION("%FT%T with microsecond fraction")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56.123456", 'T', out));
        CHECK(out == expectedUs);
    }

    SECTION("%F %T no fractional seconds")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25 12:34:56", ' ', out));
        CHECK(out == expectedNoFraction);
    }

    SECTION("%F %T with millisecond fraction")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25 12:34:56.123", ' ', out));
        CHECK(out == expectedMs);
    }

    SECTION("%F %T with microsecond fraction")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25 12:34:56.123456", ' ', out));
        CHECK(out == expectedUs);
    }

    SECTION("Single-digit fractional pads to microseconds")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56.5", 'T', out));
        CHECK(out == TimeStamp{std::chrono::microseconds{1745584496500000}});
    }

    SECTION("Two-digit fractional pads to microseconds")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56.50", 'T', out));
        CHECK(out == TimeStamp{std::chrono::microseconds{1745584496500000}});
    }

    // The epoch and the times before it are valid results and must not be taken for a failure.
    SECTION("Posix epoch is parsed (not reported as failure)")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("1970-01-01T00:00:00", 'T', out));
        CHECK(out == TimeStamp{std::chrono::microseconds{0}});
    }

    SECTION("Pre-epoch timestamp is parsed (not reported as failure)")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("1969-12-31T23:00:00", 'T', out));
        CHECK(out == TimeStamp{std::chrono::microseconds{-3600000000LL}});
    }

    // Saved sessions write UTC timestamps with a trailing Z.
    SECTION("Trailing Z after seconds")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56Z", 'T', out));
        CHECK(out == expectedNoFraction);
    }

    SECTION("Trailing Z after millisecond fraction")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56.123Z", 'T', out));
        CHECK(out == expectedMs);
    }

    SECTION("Trailing Z after microsecond fraction")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56.123456Z", 'T', out));
        CHECK(out == expectedUs);
    }

    SECTION("Trailing Z with space date/time separator")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25 12:34:56.123Z", ' ', out));
        CHECK(out == expectedMs);
    }

    // ISO 8601 allows a comma before the fraction of a second, and the common Java loggers write one. The fast path
    // takes both, so one format covers them.
    SECTION("Comma fractional separator with space date/time separator")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25 12:34:56,123", ' ', out));
        CHECK(out == expectedMs);
    }

    SECTION("Comma fractional separator with T date/time separator")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56,123", 'T', out));
        CHECK(out == expectedMs);
    }

    SECTION("Comma fractional separator at microsecond precision")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56,123456", 'T', out));
        CHECK(out == expectedUs);
    }

    SECTION("Trailing Z after comma fractional")
    {
        TimeStamp out{};
        REQUIRE(TryParseIsoTimestamp("2025-04-25T12:34:56,123Z", 'T', out));
        CHECK(out == expectedMs);
    }
}

TEST_CASE("TryParseIsoTimestamp rejects malformed inputs", "[timestamp_parsing]")
{
    TimeStamp out{};

    SECTION("Empty string")
    {
        CHECK_FALSE(TryParseIsoTimestamp("", 'T', out));
    }

    SECTION("Too short")
    {
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34", 'T', out));
    }

    SECTION("Wrong date/time separator")
    {
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25 12:34:56", 'T', out));
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56", ' ', out));
    }

    SECTION("Invalid month")
    {
        CHECK_FALSE(TryParseIsoTimestamp("2025-13-01T12:34:56", 'T', out));
        CHECK_FALSE(TryParseIsoTimestamp("2025-00-01T12:34:56", 'T', out));
    }

    SECTION("Invalid day-of-month")
    {
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-31T12:34:56", 'T', out)); // April has 30 days
        CHECK_FALSE(TryParseIsoTimestamp("2025-02-29T12:34:56", 'T', out)); // 2025 is not leap
    }

    SECTION("Invalid hour")
    {
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T24:00:00", 'T', out));
    }

    SECTION("Invalid minute")
    {
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:60:00", 'T', out));
    }

    SECTION("Non-digit in fixed positions")
    {
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:5x", 'T', out));
        CHECK_FALSE(TryParseIsoTimestamp("20a5-04-25T12:34:56", 'T', out));
    }

    SECTION("Trailing garbage after seconds")
    {
        // Numeric offsets remain on the generic parser path.
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56+00:00", 'T', out));
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56ZZ", 'T', out));
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56Zx", 'T', out));
    }

    SECTION("Empty fractional after dot")
    {
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56.", 'T', out));
        // A point followed by Z only is no fraction.
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56.Z", 'T', out));
    }

    SECTION("Empty fractional after comma")
    {
        // The same for a comma.
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56,", 'T', out));
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56,Z", 'T', out));
    }

    SECTION("Trailing garbage after fractional digits")
    {
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56.123x", 'T', out));
        CHECK_FALSE(TryParseIsoTimestamp("2025-04-25T12:34:56.123Zx", 'T', out));
    }
}

TEST_CASE("TryParseSyslogRfc3164Timestamp accepts valid inputs", "[timestamp_parsing]")
{
    // The parser fills the year in: a month after the reference month belongs to the previous year. The fixed reference
    // time gives the same year on every day the test runs.
    const auto today = date::floor<date::days>(ReferenceNow());
    const date::year_month_day nowYmd{today};
    const unsigned nowMonth = static_cast<unsigned>(nowYmd.month());

    auto expected = [&](unsigned month, int day, int hour, int minute, int second) {
        int year = static_cast<int>(nowYmd.year());
        if (month > nowMonth)
        {
            year -= 1;
        }
        const date::year_month_day ymd{date::year{year}, date::month{month}, date::day{static_cast<unsigned>(day)}};
        const auto days = date::sys_days{ymd};
        return TimeStamp{
            std::chrono::duration_cast<std::chrono::microseconds>(days.time_since_epoch()) +
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::seconds{(hour * 3600) + (minute * 60) + second}
            )
        };
    };

    SECTION("Space-padded single-digit day (`%e` shape, canonical RFC 3164)")
    {
        TimeStamp out{};
        REQUIRE(TryParseSyslogRfc3164Timestamp("Aug  8 13:25:37", out, ReferenceNow()));
        CHECK(out == expected(8, 8, 13, 25, 37));
    }

    SECTION("Zero-padded single-digit day (`%d` shape emitted by some senders)")
    {
        TimeStamp out{};
        REQUIRE(TryParseSyslogRfc3164Timestamp("Aug 08 13:25:37", out, ReferenceNow()));
        CHECK(out == expected(8, 8, 13, 25, 37));
    }

    SECTION("Two-digit day")
    {
        TimeStamp out{};
        REQUIRE(TryParseSyslogRfc3164Timestamp("Dec 31 23:59:59", out, ReferenceNow()));
        CHECK(out == expected(12, 31, 23, 59, 59));
    }

    SECTION("Every month abbreviation parses")
    {
        static constexpr std::array<std::string_view, 12> STAMPS = {
            "Jan  1 00:00:00",
            "Feb  1 00:00:00",
            "Mar  1 00:00:00",
            "Apr  1 00:00:00",
            "May  1 00:00:00",
            "Jun  1 00:00:00",
            "Jul  1 00:00:00",
            "Aug  1 00:00:00",
            "Sep  1 00:00:00",
            "Oct  1 00:00:00",
            "Nov  1 00:00:00",
            "Dec  1 00:00:00",
        };
        for (unsigned i = 0; i < STAMPS.size(); ++i)
        {
            CAPTURE(STAMPS[i]);
            TimeStamp out{};
            REQUIRE(TryParseSyslogRfc3164Timestamp(STAMPS[i], out, ReferenceNow()));
            CHECK(out == expected(i + 1, 1, 0, 0, 0));
        }
    }
}

TEST_CASE("TryParseSyslogRfc3164Timestamp rejects malformed inputs", "[timestamp_parsing]")
{
    TimeStamp out{};

    SECTION("Empty and too-short strings")
    {
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("", out, ReferenceNow()));
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Aug  8 13:25", out, ReferenceNow()));
    }

    SECTION("Unknown month abbreviation")
    {
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Xyz  8 13:25:37", out, ReferenceNow()));
        // Case-sensitive on purpose -- RFC 3164 §4.1.2 pins the canonical spelling.
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("aug  8 13:25:37", out, ReferenceNow()));
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("AUG  8 13:25:37", out, ReferenceNow()));
    }

    SECTION("Invalid day-of-month")
    {
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Feb 30 12:00:00", out, ReferenceNow()));
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Jan  0 12:00:00", out, ReferenceNow()));
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Jan 32 12:00:00", out, ReferenceNow()));
    }

    SECTION("Invalid hour / minute")
    {
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Aug  8 24:00:00", out, ReferenceNow()));
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Aug  8 12:60:00", out, ReferenceNow()));
    }

    SECTION("Trailing garbage after the seconds field")
    {
        // Only the header itself is accepted. The caller strips whatever surrounds it.
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Aug  8 13:25:37 host", out, ReferenceNow()));
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Aug  8 13:25:37Z", out, ReferenceNow()));
    }

    SECTION("Missing separator space after month")
    {
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Aug08 13:25:37", out, ReferenceNow()));
    }
}

TEST_CASE("TimestampFormat sends both syslog day shapes to the syslog parser", "[timestamp_parsing]")
{
    // Both day paddings must land on the same parser, so a sender that pads the other way still gets the year rule.
    CHECK(TimestampFormat("%b %e %H:%M:%S").Kind() == TimestampFormatKind::SyslogRfc3164NoYear);
    CHECK(TimestampFormat("%b %d %H:%M:%S").Kind() == TimestampFormatKind::SyslogRfc3164NoYear);
    CHECK(TimestampFormat("%b %H:%M:%S").Kind() == TimestampFormatKind::Generic);
}

TEST_CASE("TryParseIsoTimestamp matches date::parse for representative inputs", "[timestamp_parsing]")
{
    const std::vector<std::string> isoTInputs = {
        "1970-01-01T00:00:01",
        "2000-02-29T23:59:59", // leap year
        "2024-12-31T23:59:59.999",
        "2025-04-25T12:34:56",
        "2025-04-25T12:34:56.123",
        "2025-04-25T12:34:56.123456",
        "2099-06-15T03:04:05.000001",
    };

    for (const auto &input : isoTInputs)
    {
        CAPTURE(input);
        TimeStamp fastOut{};
        REQUIRE(TryParseIsoTimestamp(input, 'T', fastOut));

        TimestampParseScratch scratch;
        TimeStamp slowOut{};
        REQUIRE(TryParseGenericTimestamp(input, "%FT%T", scratch, slowOut));

        CHECK(fastOut == slowOut);
    }
}

TEST_CASE("TimestampFormat parses with the parser it picked", "[timestamp_parsing]")
{
    TimestampParseScratch scratch;
    TimeStamp out{};
    constexpr std::int64_t EXPECTED_US = 1745584496000000;

    SECTION("Iso8601T")
    {
        REQUIRE(TimestampFormat("%FT%T").Parse("2025-04-25T12:34:56", scratch, ReferenceNow(), out));
        CHECK(out == TimeStamp{std::chrono::microseconds{EXPECTED_US}});
    }

    SECTION("Iso8601Space")
    {
        REQUIRE(TimestampFormat("%F %T").Parse("2025-04-25 12:34:56", scratch, ReferenceNow(), out));
        CHECK(out == TimeStamp{std::chrono::microseconds{EXPECTED_US}});
    }

    SECTION("Compiled")
    {
        REQUIRE(
            TimestampFormat("%Y-%m-%dT%H:%M:%S%Ez").Parse("2025-04-25T14:34:56+02:00", scratch, ReferenceNow(), out)
        );
        CHECK(out == TimeStamp{std::chrono::microseconds{EXPECTED_US}});
    }

    SECTION("Generic")
    {
        REQUIRE(TimestampFormat("%D %T").Parse("04/25/25 12:34:56", scratch, ReferenceNow(), out));
        CHECK(out == TimeStamp{std::chrono::microseconds{EXPECTED_US}});
    }

    SECTION("Malformed input fails")
    {
        CHECK_FALSE(TimestampFormat("%Y-%m-%dT%H:%M:%S%Ez").Parse("not a date", scratch, ReferenceNow(), out));
        CHECK_FALSE(TimestampFormat("%D %T").Parse("not a date", scratch, ReferenceNow(), out));
    }

    SECTION("Rejected never matches")
    {
        CHECK_FALSE(TimestampFormat("%F %0S").Parse("2025-04-25 12", scratch, ReferenceNow(), out));
    }
}

TEST_CASE("Default parse formats accept Apache error log timestamps", "[timestamp_parsing]")
{
    // 2026-03-01 00:00:00 UTC; Apache writes 0, 3, or 6 fraction digits.
    constexpr std::int64_t BASE_US = 1772323200000000;
    const std::vector<std::pair<std::string, std::int64_t>> cases = {
        {"Sun Mar 01 00:00:00 2026", BASE_US},
        {"Sun Mar 01 00:00:00.057 2026", BASE_US + 57000},
        {"Sun Mar 01 00:00:00.290122 2026", BASE_US + 290122},
    };

    for (const auto &[input, expectedUs] : cases)
    {
        CAPTURE(input);
        TimestampParseScratch scratch;
        std::optional<TimeStamp> parsed;
        for (const std::string &format : DefaultTimeParseFormats())
        {
            TimeStamp out{};
            if (TimestampFormat(format).Parse(input, scratch, ReferenceNow(), out))
            {
                parsed = out;
                break;
            }
        }
        REQUIRE(parsed.has_value());
        CHECK(parsed->time_since_epoch().count() == expectedUs);
    }
}

TEST_CASE("TryParseSyslogRfc3164Timestamp year rollover uses the reference instant", "[timestamp_parsing]")
{
    TimeStamp out{};
    const auto january = date::sys_days{date::year{2026} / date::January / 15};
    REQUIRE(TryParseSyslogRfc3164Timestamp("Dec 31 23:59:59", out, january));
    const date::year_month_day ymdJan{date::floor<date::days>(out)};
    CHECK(static_cast<int>(ymdJan.year()) == 2025);

    const auto december = date::sys_days{date::year{2026} / date::December / 15};
    REQUIRE(TryParseSyslogRfc3164Timestamp("Dec 31 23:59:59", out, december));
    const date::year_month_day ymdDec{date::floor<date::days>(out)};
    CHECK(static_cast<int>(ymdDec.year()) == 2026);
}

TEST_CASE("Generic timestamps never read fraction digits as an offset", "[timestamp_parsing]")
{
    const std::string format = "%d-%m-%Y %T%Ez";
    TimestampParseScratch scratch;
    TimeStamp parsed;

    for (const std::string text : {"12-03-2024 10:00:00.1234567", "12-03-2024 10:00:00.12345678"})
    {
        INFO(text);
        CHECK_FALSE(TryParseGenericTimestamp(text, format, scratch, parsed));
    }

    REQUIRE(TryParseGenericTimestamp("12-03-2024 10:00:00.123456+01:00", format, scratch, parsed));
    const TimeStamp expected = parsed;
    REQUIRE(TryParseGenericTimestamp("12-03-2024 10:00:00.123456789+01:00", format, scratch, parsed));
    CHECK(parsed == expected);
}

TEST_CASE("IsNaiveTimestamp finds values that name no zone", "[timestamp_parsing]")
{
    CHECK(IsNaiveTimestamp("2024-01-01T10:00:00", TimestampFormat("%FT%T")));
    CHECK_FALSE(IsNaiveTimestamp("2024-01-01T10:00:00Z", TimestampFormat("%FT%T")));
    CHECK_FALSE(IsNaiveTimestamp("2024-01-01T10:00:00+01:00", TimestampFormat("%FT%T%Ez")));
    CHECK(IsNaiveTimestamp("Jan  1 10:00:00", TimestampFormat("%b %e %H:%M:%S")));
}

TEST_CASE("TryParseGenericTimestamp rejects a format with a large number in it", "[timestamp_parsing]")
{
    TimestampParseScratch scratch;
    TimeStamp parsed;

    // The digits would overflow an int inside the general parser.
    CHECK_FALSE(TryParseGenericTimestamp("1", "%0000003000000000000000000", scratch, parsed));
    CHECK_FALSE(TryParseGenericTimestamp("1", "%t3333333333333333333EG", scratch, parsed));
    // A wide seconds field could take a value that overflows the microsecond count.
    CHECK_FALSE(TryParseGenericTimestamp("1000007765070394765", "%2024S", scratch, parsed));
    // A width of zero would mean no limit.
    CHECK_FALSE(TryParseGenericTimestamp("5700000000000000", "%000S", scratch, parsed));
    // A sign takes the only character of a one-wide signed field, which leaves the digits without a limit.
    CHECK_FALSE(TryParseGenericTimestamp("-8880000777777777777777777", "%1G %z", scratch, parsed));
    CHECK_FALSE(TryParseGenericTimestamp("-88800007777777777-05-01", "%1Y-%m-%d", scratch, parsed));
    // A century is multiplied by 100 to add a two-digit year, which overflows for a century of eight digits.
    CHECK_FALSE(TryParseGenericTimestamp("90040001 01", "%8C %y", scratch, parsed));
    // Short widths and literal digits stay valid.
    CHECK(TryParseGenericTimestamp("2024-05-01", "%4Y-%m-%d", scratch, parsed));
    CHECK(TryParseGenericTimestamp("%1 2024-05-01", "%%1 %Y-%m-%d", scratch, parsed));
}

TEST_CASE("Feb 29 in a syslog timestamp parses with a leap-year reference only", "[timestamp_parsing]")
{
    TimeStamp out{};
    const auto at = [](int year, unsigned month, unsigned day) {
        return std::chrono::system_clock::time_point{
            std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}}
        };
    };
    CHECK(TryParseSyslogRfc3164Timestamp("Feb 29 12:00:00", out, at(2024, 6, 1)));
    CHECK(out.time_since_epoch().count() == UtcMicros(2024, 2, 29, 12, 0, 0));
    CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Feb 29 12:00:00", out, at(2025, 6, 1)));
}

TEST_CASE("An ISO timestamp with a broken date or time is refused", "[timestamp_parsing]")
{
    for (const std::string_view text : {
             "x025-04-25T12:34:56",
             "2025/04-25T12:34:56",
             "2025-x4-25T12:34:56",
             "2025-04/25T12:34:56",
             "2025-04-x5T12:34:56",
             "2025-04-25T1x:34:56",
             "2025-04-25T12-34:56",
             "2025-04-25T12:3x:56",
             "2025-04-25T12:34-56",
             "2025-04-25T12:34:5x",
             "2025-04-25T12:34:56.",
         })
    {
        CAPTURE(text);
        TimeStamp out{};
        CHECK_FALSE(TryParseIsoTimestamp(text, 'T', out));
    }
}

TEST_CASE("An ISO timestamp with a broken offset is refused", "[timestamp_parsing]")
{
    for (const std::string_view offset :
         {"", "x", "+", "+1:2", "+:30", "+123:00", "+01:3x", "+0x:00", "+12x4", "+x2", "+123", "+24", "+01:60"})
    {
        CAPTURE(offset);
        TimeStamp out{};
        CHECK_FALSE(TryParseIsoOffsetTimestamp("2025-04-25T12:34:56" + std::string(offset), 'T', out));
    }
}

TEST_CASE("A syslog timestamp with a broken part is refused", "[timestamp_parsing]")
{
    for (const std::string_view text : {
             "Xxx  8 12:34:56",
             "Aug-08 12:34:56",
             "Aug  x 12:34:56",
             "Aug 00 12:34:56",
             "Aug 32 12:34:56",
             "Aug 08T12:34:56",
             "Aug 08 1x:34:56",
             "Aug 08 12-34:56",
             "Aug 08 12:3x:56",
             "Aug 08 12:34-56",
             "Aug 08 12:34:5x",
             "Aug 08 24:00:00",
             "Aug 08 12:60:00",
             "Aug 08 12:34:56 ",
         })
    {
        CAPTURE(text);
        TimeStamp out{};
        CHECK_FALSE(TryParseSyslogRfc3164Timestamp(text, out, std::chrono::system_clock::time_point{}));
    }
}
