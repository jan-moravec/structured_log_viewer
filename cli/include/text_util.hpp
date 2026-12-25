#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace slp
{

/** @brief Returns @p text with ASCII letters lower-cased. */
[[nodiscard]] std::string AsciiLower(std::string_view text);

/** @brief Whether @p lhs and @p rhs are equal, ignoring ASCII case. */
[[nodiscard]] bool EqualsIgnoreCase(std::string_view lhs, std::string_view rhs) noexcept;

/** @brief Whether @p text starts with @p prefix, ignoring ASCII case. */
[[nodiscard]] bool StartsWithIgnoreCase(std::string_view text, std::string_view prefix) noexcept;

/** @brief Joins @p parts with `", "`. */
[[nodiscard]] std::string JoinComma(const std::vector<std::string> &parts);

/**
 * @brief Writes control characters as escapes, so text from a log stays on one line and cannot steer the terminal.
 *
 * A line break becomes \n, a tab \t and an escape character \x1b. Everything else stays as it is. It is for output
 * that people read; the export formats have their own escaping.
 */
[[nodiscard]] std::string EscapeControls(std::string_view text);

/** @brief Splits @p text on commas, trims surrounding whitespace, and drops empty parts. */
[[nodiscard]] std::vector<std::string> SplitCsv(std::string_view text);

} // namespace slp
