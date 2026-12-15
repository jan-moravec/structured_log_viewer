#include <loglib/config/column.hpp>
#include <loglib/core/log_level.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace loglib;

TEST_CASE("IsLevelKeyName recognises canonical level aliases case-insensitively", "[log_level]")
{
    // Long-form / classic.
    CHECK(IsLevelKeyName("level"));
    CHECK(IsLevelKeyName("Level"));
    CHECK(IsLevelKeyName("LEVEL"));
    CHECK(IsLevelKeyName("severity"));
    CHECK(IsLevelKeyName("Severity"));
    CHECK(IsLevelKeyName("loglevel"));
    CHECK(IsLevelKeyName("LogLevel"));
    CHECK(IsLevelKeyName("log_level"));
    CHECK(IsLevelKeyName("LOG_LEVEL"));
    CHECK(IsLevelKeyName("log.level"));
    CHECK(IsLevelKeyName("Log.Level"));
    CHECK(IsLevelKeyName("lvl"));
    CHECK(IsLevelKeyName("LVL"));
    CHECK(IsLevelKeyName("levelname"));
    CHECK(IsLevelKeyName("LevelName"));
    CHECK(IsLevelKeyName("priority"));
    CHECK(IsLevelKeyName("Priority"));

    // Short forms. The dictionary-content check in
    // `MaybePromoteToLevel` is the safety net against false positives.
    CHECK(IsLevelKeyName("l"));
    CHECK(IsLevelKeyName("L"));
    CHECK(IsLevelKeyName("lv"));
    CHECK(IsLevelKeyName("LV"));
    CHECK(IsLevelKeyName("lev"));
    CHECK(IsLevelKeyName("Lev"));
    CHECK(IsLevelKeyName("sev"));
    CHECK(IsLevelKeyName("SEV"));
    CHECK(IsLevelKeyName("s"));
    CHECK(IsLevelKeyName("S"));
    CHECK(IsLevelKeyName("loglvl"));
    CHECK(IsLevelKeyName("LogLvl"));

    // OpenTelemetry / ECS / GCP.
    CHECK(IsLevelKeyName("severity_text"));
    CHECK(IsLevelKeyName("Severity_Text"));
    CHECK(IsLevelKeyName("severity.text"));
    CHECK(IsLevelKeyName("severitytext"));
    CHECK(IsLevelKeyName("SeverityText"));
    CHECK(IsLevelKeyName("log_severity"));
    CHECK(IsLevelKeyName("log.severity"));
    CHECK(IsLevelKeyName("logseverity"));
    CHECK(IsLevelKeyName("LogSeverity"));

    // Separator variants of `levelname`.
    CHECK(IsLevelKeyName("level_name"));
    CHECK(IsLevelKeyName("Level_Name"));
    CHECK(IsLevelKeyName("level.name"));

    // Structured-JSON convention.
    CHECK(IsLevelKeyName("@level"));
    CHECK(IsLevelKeyName("@LEVEL"));

    // Non-matches: exact equality, not prefix / substring.
    CHECK_FALSE(IsLevelKeyName("status"));
    CHECK_FALSE(IsLevelKeyName("timestamp"));
    CHECK_FALSE(IsLevelKeyName(""));
    CHECK_FALSE(IsLevelKeyName("levelish"));
    CHECK_FALSE(IsLevelKeyName("la"));
    CHECK_FALSE(IsLevelKeyName("lengthy"));
    CHECK_FALSE(IsLevelKeyName("severities"));
    CHECK_FALSE(IsLevelKeyName("ll"));
    CHECK_FALSE(IsLevelKeyName(" level"));
    CHECK_FALSE(IsLevelKeyName("level "));
}

TEST_CASE("ParseLevelName matches the documented alias table", "[log_level]")
{
    // Every alias in `BUILTIN_ALIASES`, plus mixed-case spellings for
    // each new short-form/library-specific entry. Keeps the table in
    // sync with the header docstring.
    using Expected = std::pair<std::string_view, LogLevel>;
    constexpr std::array<Expected, 52> CASES = {
        {
            // Trace
            {"trace", LogLevel::Trace},
            {"TRACE", LogLevel::Trace},
            {"trc", LogLevel::Trace},
            {"Trc", LogLevel::Trace},
            {"t", LogLevel::Trace},
            {"T", LogLevel::Trace},
            {"finer", LogLevel::Trace},
            {"Finer", LogLevel::Trace},
            {"finest", LogLevel::Trace},
            {"FINEST", LogLevel::Trace},
            {"silly", LogLevel::Trace},
            {"Silly", LogLevel::Trace},
            // Debug
            {"debug", LogLevel::Debug},
            {"dbg", LogLevel::Debug},
            {"d", LogLevel::Debug},
            {"D", LogLevel::Debug},
            {"verbose", LogLevel::Trace},
            {"vrb", LogLevel::Trace},
            {"VRB", LogLevel::Trace},
            {"v", LogLevel::Trace},
            {"V", LogLevel::Trace},
            {"fine", LogLevel::Debug},
            {"Fine", LogLevel::Debug},
            // Info
            {"info", LogLevel::Info},
            {"inf", LogLevel::Info},
            {"INF", LogLevel::Info},
            {"i", LogLevel::Info},
            {"I", LogLevel::Info},
            {"Information", LogLevel::Info},
            {"informational", LogLevel::Info},
            {"notice", LogLevel::Info},
            // Warn
            {"warn", LogLevel::Warn},
            {"WARNING", LogLevel::Warn},
            {"wrn", LogLevel::Warn},
            {"WRN", LogLevel::Warn},
            {"w", LogLevel::Warn},
            {"W", LogLevel::Warn},
            // Error
            {"error", LogLevel::Error},
            {"ERR", LogLevel::Error},
            {"severe", LogLevel::Error},
            {"e", LogLevel::Error},
            {"E", LogLevel::Error},
            // Fatal
            {"fatal", LogLevel::Fatal},
            {"critical", LogLevel::Fatal},
            {"crit", LogLevel::Fatal},
            {"emerg", LogLevel::Fatal},
            {"ftl", LogLevel::Fatal},
            {"FTL", LogLevel::Fatal},
            {"f", LogLevel::Fatal},
            {"F", LogLevel::Fatal},
            {"fault", LogLevel::Fatal},
            {"Fault", LogLevel::Fatal},
        },
    };
    for (const auto &[input, expected] : CASES)
    {
        CAPTURE(input);
        const auto actual = ParseLevelName(input);
        REQUIRE(actual.has_value());
        CHECK(*actual == expected);
    }

    CHECK_FALSE(ParseLevelName("").has_value());
    CHECK_FALSE(ParseLevelName("INFOZ").has_value()); // near-miss of "info"; alias table is exact-match only
    CHECK_FALSE(ParseLevelName("unknown").has_value());
    CHECK_FALSE(ParseLevelName("\\t info").has_value());
    // Deliberately *not* built-in (see header + README). Catches
    // drift if they're added without updating the docs.
    CHECK_FALSE(ParseLevelName("config").has_value());
    CHECK_FALSE(ParseLevelName("default").has_value());
    CHECK_FALSE(ParseLevelName("http").has_value());
    // Numeric-string levels: handled via `levelMapping`, not built-in.
    CHECK_FALSE(ParseLevelName("10").has_value());
    CHECK_FALSE(ParseLevelName("30").has_value());
    CHECK_FALSE(ParseLevelName("0").has_value());
}

TEST_CASE("CanonicalLevelName mirrors the LogLevel enum", "[log_level]")
{
    CHECK(CanonicalLevelName(LogLevel::Trace) == "Trace");
    CHECK(CanonicalLevelName(LogLevel::Debug) == "Debug");
    CHECK(CanonicalLevelName(LogLevel::Info) == "Info");
    CHECK(CanonicalLevelName(LogLevel::Warn) == "Warn");
    CHECK(CanonicalLevelName(LogLevel::Error) == "Error");
    CHECK(CanonicalLevelName(LogLevel::Fatal) == "Fatal");
    CHECK(CanonicalLevelName(LogLevel::Unknown) == "Unknown");
}

TEST_CASE("ResolveLevel honours per-column alias overrides", "[log_level]")
{
    const std::vector<std::pair<std::string, std::string>> overrides{
        {"PANIC", "Fatal"},
        // Bogus canonical name -- ignored.
        {"WAT", "NotARealLevel"},
        // Re-map a built-in alias to a different level.
        {"warn", "Error"},
        // Numeric mapping: numbers are deliberately *not* in the
        // built-in table, but `levelMapping` makes them work when the
        // producer emits them as JSON strings.
        {"30", "Info"},
        {"40", "Warn"},
    };

    CHECK(ResolveLevel("PANIC", overrides) == LogLevel::Fatal);
    // Override takes precedence over built-in.
    CHECK(ResolveLevel("warn", overrides) == LogLevel::Error);
    // Invalid override falls through to built-in (no match here).
    CHECK_FALSE(ResolveLevel("WAT", overrides).has_value());
    // Built-in alias still works for entries not in overrides.
    CHECK(ResolveLevel("info", overrides) == LogLevel::Info);
    // Numeric strings only resolve through the per-column mapping.
    CHECK(ResolveLevel("30", overrides) == LogLevel::Info);
    CHECK(ResolveLevel("40", overrides) == LogLevel::Warn);
    CHECK_FALSE(ResolveLevel("50", overrides).has_value());
    // New short-form built-ins still resolve when no override matches.
    CHECK(ResolveLevel("inf", overrides) == LogLevel::Info);
    CHECK(ResolveLevel("i", overrides) == LogLevel::Info);
    CHECK(ResolveLevel("ftl", overrides) == LogLevel::Fatal);
}
