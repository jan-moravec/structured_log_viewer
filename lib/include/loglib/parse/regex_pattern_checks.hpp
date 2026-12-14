/**
 * @brief Checks a regex pattern without parsing anything.
 *
 * The regex format takes its pattern from a FormatSpec, so a pattern comes from configuration and not from the file. A
 * dialog that lets a user type a pattern or a header anchor, or edit a regex template, uses these functions to report a
 * mistake before the pattern is used. Each compiles the pattern with the same flags the regex format uses and throws
 * the compiled pattern away, so they are cheap one-off checks and not a setup for parsing. Reading a regex template
 * runs ValidateRegexPattern and ValidateHeaderAnchor too, so a template file cannot hold a pattern that they refuse.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/core/error.hpp"

#include <expected>
#include <string_view>

namespace loglib
{

/**
 * @brief Checks a pattern for the regex format.
 *
 * The pattern must not be empty, must compile, and must have at least one named group written as (?<Name>...). The
 * error message is worded like the one a parse reports, and the offset is set when the pattern does not compile.
 */
[[nodiscard]] std::expected<void, ValidationError> ValidateRegexPattern(std::string_view pattern);

/**
 * @brief Checks the pattern that recognizes the first line of a record. An empty anchor means the main pattern is used.
 * A non-empty one must compile but does not need named groups.
 */
[[nodiscard]] std::expected<void, ValidationError> ValidateHeaderAnchor(std::string_view anchor);

/**
 * @brief True if the pattern compiles and matches the whole line, which means the regex format would produce a row for
 * it.
 *
 * It uses the same anchoring flags as detection. The regex template editor uses it to test a pattern against the sample
 * lines before saving. It returns false for a pattern that does not compile, a line that does not match, and a match
 * that goes over a PCRE2 limit. Call ValidateRegexPattern first to get the compile error.
 */
[[nodiscard]] bool PatternMatchesLine(std::string_view pattern, std::string_view line);

} // namespace loglib
