#include "loglib/core/log_level.hpp"

#include "loglib/core/ascii_case.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>

namespace loglib
{

namespace
{

struct LevelAlias
{
    std::string_view alias;
    LogLevel level;
};

/**
 * The built-in alias table, compared without regard to case. Aliases for Unknown are left out, because ParseLevelName
 * already returns no value when nothing matches. Single-letter aliases cover Android, glog and many embedded loggers.
 * Callers guard against false positives by checking the column name. Verbose maps to Trace, as in Serilog and Android.
 * Numeric levels of Bunyan, Pino and syslog are left out, because the conventions disagree and numeric JSON never
 * reaches the dictionary. Use a per-column levelMapping for them.
 */
constexpr std::array<LevelAlias, 37> BUILTIN_ALIASES = {{
    // Trace
    {.alias = "trace", .level = LogLevel::Trace},
    {.alias = "trc", .level = LogLevel::Trace},
    {.alias = "t", .level = LogLevel::Trace},
    {.alias = "finer", .level = LogLevel::Trace},
    {.alias = "finest", .level = LogLevel::Trace},
    {.alias = "silly", .level = LogLevel::Trace},
    {.alias = "verbose", .level = LogLevel::Trace},
    {.alias = "vrb", .level = LogLevel::Trace},
    {.alias = "v", .level = LogLevel::Trace},
    // Debug
    {.alias = "debug", .level = LogLevel::Debug},
    {.alias = "dbg", .level = LogLevel::Debug},
    {.alias = "d", .level = LogLevel::Debug},
    {.alias = "fine", .level = LogLevel::Debug},
    // Info
    {.alias = "info", .level = LogLevel::Info},
    {.alias = "inf", .level = LogLevel::Info},
    {.alias = "i", .level = LogLevel::Info},
    {.alias = "information", .level = LogLevel::Info},
    {.alias = "informational", .level = LogLevel::Info},
    {.alias = "notice", .level = LogLevel::Info},
    // Warn
    {.alias = "warn", .level = LogLevel::Warn},
    {.alias = "wrn", .level = LogLevel::Warn},
    {.alias = "w", .level = LogLevel::Warn},
    {.alias = "warning", .level = LogLevel::Warn},
    // Error
    {.alias = "error", .level = LogLevel::Error},
    {.alias = "err", .level = LogLevel::Error},
    {.alias = "e", .level = LogLevel::Error},
    {.alias = "severe", .level = LogLevel::Error},
    // Fatal
    {.alias = "fatal", .level = LogLevel::Fatal},
    {.alias = "ftl", .level = LogLevel::Fatal},
    {.alias = "f", .level = LogLevel::Fatal},
    {.alias = "critical", .level = LogLevel::Fatal},
    {.alias = "crit", .level = LogLevel::Fatal},
    {.alias = "emerg", .level = LogLevel::Fatal},
    {.alias = "emergency", .level = LogLevel::Fatal},
    {.alias = "panic", .level = LogLevel::Fatal},
    {.alias = "alert", .level = LogLevel::Fatal},
    {.alias = "fault", .level = LogLevel::Fatal},
}};

} // namespace

std::string_view CanonicalLevelName(LogLevel level) noexcept
{
    switch (level)
    {
    case LogLevel::Trace:
        return "Trace";
    case LogLevel::Debug:
        return "Debug";
    case LogLevel::Info:
        return "Info";
    case LogLevel::Warn:
        return "Warn";
    case LogLevel::Error:
        return "Error";
    case LogLevel::Fatal:
        return "Fatal";
    case LogLevel::Unknown:
    default:
        return "Unknown";
    }
}

bool IsLevelKeyName(std::string_view key) noexcept
{
    // The names are matched without regard to case and without allocating, because this runs once per column per
    // batch. The result is advisory: a false positive, such as a length column called l, is caught by the dictionary
    // check of type detection.
    static constexpr std::array<std::string_view, 23> LEVEL_KEYS = {
        // Long-form and classic.
        "level",
        "severity",
        "loglevel",
        "log.level",
        "log_level",
        "lvl",
        "levelname",
        "priority",
        // Short forms of compact and embedded loggers.
        "l",
        "lv",
        "lev",
        "sev",
        "s",
        "loglvl",
        // OpenTelemetry, ECS and GCP.
        "severity_text",
        "severity.text",
        "severitytext",
        "log_severity",
        "log.severity",
        "logseverity",
        // Separator variants of levelname.
        "level_name",
        "level.name",
        // Serilog and Datadog.
        "@level",
    };
    return std::ranges::any_of(LEVEL_KEYS, [key](std::string_view value) { return EqualsIgnoreCaseAscii(key, value); });
}

std::optional<LogLevel> ParseLevelName(std::string_view bytes) noexcept
{
    if (bytes.empty())
    {
        return std::nullopt;
    }
    for (const LevelAlias &entry : BUILTIN_ALIASES)
    {
        if (EqualsIgnoreCaseAscii(bytes, entry.alias))
        {
            return entry.level;
        }
    }
    return std::nullopt;
}

std::optional<LogLevel> ResolveLevel(
    std::string_view bytes, std::span<const std::pair<std::string, std::string>> overrides
) noexcept
{
    // Overrides win over the built-in table so callers can remap any alias.
    for (const auto &[alias, canonicalName] : overrides)
    {
        if (!EqualsIgnoreCaseAscii(bytes, alias))
        {
            continue;
        }
        // Resolve canonical side through the alias table (accepts any
        // casing). Invalid canonical strings fall through to the next
        // override and eventually to the built-in lookup, per header.
        if (const auto resolved = ParseLevelName(canonicalName); resolved.has_value())
        {
            return resolved;
        }
    }
    return ParseLevelName(bytes);
}

} // namespace loglib
