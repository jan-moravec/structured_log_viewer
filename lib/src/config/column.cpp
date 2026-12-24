#include "loglib/config/column.hpp"

#include "loglib/core/ascii_case.hpp"

#include <algorithm>
#include <array>
#include <string_view>

namespace loglib
{

bool IsTimeKeyName(std::string_view key) noexcept
{
    static constexpr std::array<std::string_view, 6> NAMES = {
        "timestamp",
        "time",
        "ts",
        "@timestamp",
        "datetime",
        "created_at",
    };
    return std::ranges::any_of(NAMES, [key](std::string_view name) { return EqualsIgnoreCaseAscii(key, name); });
}

bool IsLevelKeyName(std::string_view key) noexcept
{
    // The names are matched without regard to case and without allocating, because this runs once per column per batch.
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

bool MayHoldLevels(const Column &column) noexcept
{
    return column.type == ColumnType::Level || (column.autoDetect && std::ranges::any_of(column.keys, IsLevelKeyName));
}

} // namespace loglib
