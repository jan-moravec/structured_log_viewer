/**
 * @brief A log format and its settings, as one value.
 *
 * A FormatSpec says which format a log is read in and how it is set up: the pattern of the regex format and how lines
 * continue a record. Format detection returns one, ParseFile and ParseStream parse with one, and a
 * saved source stores one, so the same information is never kept in three shapes.
 *
 * The set of formats is closed by design. Users add formats as regex templates. A new built-in format means a new line
 * decoder, detection rule and LogFormat value in the library.
 *
 * This is part of the config module, because the configuration file saves it.
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace loglib
{

/**
 * @brief The format a source is read in.
 *
 * In the saved file it is a string such as json, logfmt, csv or regex. New values go at the end and the order never
 * changes.
 */
enum class LogFormat
{
    Json,
    Logfmt,
    Csv,
    /** @brief A regex with named groups. It needs a pattern and refuses to run without one. */
    Regex,
};

/**
 * @brief How lines after the first line of a record join it.
 *
 * - None: every line is parsed on its own.
 * - Indented: lines that start with a space or tab continue the previous record.
 * - UntilNextHeader: lines that do not match the header pattern continue the previous record. Only the regex format has
 *   a header pattern.
 *
 * With any mode but None, the regex format appends the continuation text to the last named capture of the pattern,
 * which must be a string. Logfmt appends it to the last field of the record.
 */
enum class ContinuationMode : uint8_t
{
    None = 0,
    Indented,
    UntilNextHeader,
};

/** @brief The name used for a mode in saved files. */
[[nodiscard]] std::string_view ContinuationModeName(ContinuationMode mode) noexcept;

/** @brief Reads a mode from its saved name. Returns nullopt for an unknown name. */
[[nodiscard]] std::optional<ContinuationMode> ParseContinuationMode(std::string_view name) noexcept;

/** @brief The settings of the regex format. */
struct RegexSettings
{
    /**
     * @brief The PCRE2 pattern, with named groups written as (?<Name>...). An empty pattern makes the parser report one
     * error.
     */
    std::string pattern;

    /**
     * @brief The pattern that recognizes the first line of a record in UntilNextHeader mode. Empty means the pattern
     * itself does.
     */
    std::string headerAnchor;

    friend bool operator==(const RegexSettings &, const RegexSettings &) = default;
};

/** @brief A format together with the settings that apply to it. */
struct FormatSpec
{
    LogFormat format = LogFormat::Json;

    /** @brief The settings of the regex format. Other formats ignore them. */
    RegexSettings regex;

    /**
     * @brief How lines after the first line of a record join it. Logfmt and regex read it, and JSON and CSV ignore it.
     * Logfmt has no header pattern, so it treats UntilNextHeader as Indented.
     */
    ContinuationMode continuation = ContinuationMode::None;

    friend bool operator==(const FormatSpec &, const FormatSpec &) = default;
};

} // namespace loglib
