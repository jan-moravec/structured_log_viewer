/**
 * @brief Description of a table column as the user configured it.
 *
 * A Column names the log keys it shows, how its values are parsed and printed, and which type it has. The type decides
 * how the column is detected, sorted and filtered. The header also defines the default print and time parse formats and
 * the rules that pick a column type from a key name. A column is a plain value that can be saved to and loaded from
 * JSON.
 *
 * This is part of the config module.
 */
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib
{

/**
 * @brief The type of a column. It decides how the column is detected, shown, sorted and filtered.
 *
 * Automatic detection looks at a column only if its type is Any and its autoDetect flag is set. In a saved file the
 * keys are written in lowerCamelCase, and a type is written only for a column whose autoDetect flag is off.
 *
 * - Any: no check on the kind of value. With autoDetect on, the column is either not decided yet or decided as Any,
 * because it mixes booleans and numbers or its first values were only text too long for an enumeration. With autoDetect
 * off, the user wants any value accepted. It sorts and filters as text.
 * - String: text is expected. Values of other kinds are reported by the column health check.
 * - Boolean: true and false, with false sorting first.
 * - Integer: only integers were seen.
 * - Floating: only floating-point numbers were seen.
 * - Number: a mix of integers and floating-point numbers.
 * - Time: timestamps.
 * - Enumeration: a small set of values, stored as ids into a dictionary. Detection chooses it only for short values.
 * - Level: an enumeration of log levels. It sorts, filters and is styled by severity.
 */
enum class ColumnType
{
    Any,
    String,
    Boolean,
    Integer,
    Floating,
    Number,
    Time,
    Enumeration,
    Level,
};

/**
 * @brief One column of the table, as saved in the configuration: its header, keys, type and options for display and
 * parsing.
 */
struct Column
{
    /** @brief The title shown above the column. */
    std::string header;

    /**
     * @brief The log keys whose values fill the column. A row uses the first key it has.
     *
     * A key can name a JSON object by its dotted path. If the column has the type String and autoDetect off, the parser
     * stores that object as its JSON text under the key instead of flattening it.
     */
    std::vector<std::string> keys;

    /**
     * @brief How values are shown. For times it is a time format, and for numbers and booleans a fmt format string.
     * Strings ignore it. The default is empty, which a ColumnLayout replaces by DEFAULT_PRINT_FORMAT or, for a Time
     * column, by DEFAULT_TIME_PRINT_FORMAT.
     */
    std::string printFormat;

    /**
     * @brief The column type. New columns start as Any, which makes them candidates for detection.
     *
     * Turning a column into a Time column is permanent until the table is reset. A column detected as an enumeration
     * can be demoted when it overflows, but only while autoDetect is on. A configuration file holds the type only when
     * autoDetect is off, so a detected type stays with the table and is detected again after a load.
     */
    ColumnType type = ColumnType::Any;

    /** @brief The time formats to try, in order, for a Time column. The default is none. */
    std::vector<std::string> parseFormats;

    /**
     * @brief Whether a view shows the column. A hidden column stays in the table, so sorting and filtering still use
     * its data. The default is visible.
     */
    bool visible = true;

    /**
     * @brief Extra level names for a Level column, as pairs of an alias and a level name.
     *
     * An alias matches the text of a value without regard to case, and the level name must be one of the LogLevel
     * names such as Info or Warn. These pairs are added to the built-in aliases. Other columns ignore them. The default
     * is none.
     */
    std::vector<std::pair<std::string, std::string>> levelMapping;

    /**
     * @brief True when the detector owns the column: it classifies new Any columns and demotes enumerations that
     * overflow or turn out to hold text. False when the user fixed the type, and then it never changes by itself. The
     * default is true. A file written without a type for a column loads it with this flag on.
     */
    bool autoDetect = true;
};

/**
 * @brief The print format of a new Time column: the date and the time of day, with the fraction of a second. Cells also
 * use it when the zone cannot apply the format of their column.
 */
inline constexpr const char *DEFAULT_TIME_PRINT_FORMAT = "%F %H:%M:%S";

/** @brief The print format of a new column of any other type, which prints a value as it is. */
inline constexpr const char *DEFAULT_PRINT_FORMAT = "{}";

/**
 * @brief The time formats a new Time column starts with, also used when the user sets a column to Time and leaves the
 * list empty.
 *
 * The list is kept in one place so that every place that seeds it agrees. The order matters, because formats are tried
 * in order and the first match wins. The ISO 8601 forms come first because they cover most JSON, logfmt and RFC 5424
 * logs, and they take a fast path. The other formats match the shipped regex templates, so their timestamps become
 * times without the user editing the column:
 * - %d/%b/%Y:%H:%M:%S %z is the Apache and nginx common log format.
 * - %b %e %H:%M:%S and %b %d %H:%M:%S are the RFC 3164 syslog header, with a space or zero padded day and no year. The
 *   current year is filled in.
 * - %a %b %d %H:%M:%S %Y is the Apache error log. %S also reads an optional fraction of a second.
 *
 * Every added format widens the set of values treated as times. Keep a new format specific, with literal separators,
 * so it fails on other text. A format that is too loose at the end of the list can turn a numeric column into a Time
 * column.
 */
[[nodiscard]] inline std::vector<std::string> DefaultTimeParseFormats()
{
    return {
        "%FT%T%Ez",
        "%F %T%Ez",
        "%FT%T",
        "%F %T",
        "%d/%b/%Y:%H:%M:%S %z",
        "%b %e %H:%M:%S",
        "%b %d %H:%M:%S",
        "%a %b %d %H:%M:%S %Y",
    };
}

/**
 * @brief True when the name of a key marks a timestamp: timestamp, time, ts, @timestamp, datetime or created_at, in any
 * letter case.
 *
 * The table makes a Time column for a new key with such a name, and the parser converts the values of such a key to
 * timestamps while it parses. Both use this one rule, so they always agree. The bare name t is not on the list, because
 * it is too often something else, such as a thread or a tag.
 */
[[nodiscard]] bool IsTimeKeyName(std::string_view key) noexcept;

/**
 * @brief True if the key is a known name for a log level field, such as level or severity, ignoring case.
 *
 * Type detection only turns an enumeration into a Level column for such keys. The result is advisory: a false positive,
 * such as a length column called l, is caught by the dictionary check of type detection.
 */
[[nodiscard]] bool IsLevelKeyName(std::string_view key) noexcept;

/**
 * @brief True if the column is a Level column, or if type detection may make it one because a key names a level.
 *
 * Type detection can change such a column between Level, Enumeration and String as rows arrive. A column whose other
 * type was set by the user stays as it is, so the answer for it is false.
 */
[[nodiscard]] bool MayHoldLevels(const Column &column) noexcept;

} // namespace loglib
