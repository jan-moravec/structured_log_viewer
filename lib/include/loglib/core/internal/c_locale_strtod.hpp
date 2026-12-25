/**
 * @brief Reads floating-point text with a dot as the decimal separator under every system locale.
 *
 * The standard strtod follows the locale of the process. The desktop program runs in the user's locale, and where that
 * locale writes a comma, strtod stops at the dot of 0.1. Some standard libraries have no from_chars for floating-point
 * numbers, so the query parser and the scalar typing of the text parsers use this function instead.
 *
 * This is part of the core module.
 */
#pragma once

namespace loglib::internal
{

/**
 * @brief Works like strtod in the C locale, whatever the locale of the process or thread is.
 *
 * It accepts everything strtod does, including leading spaces, hexadecimal numbers, infinity and NaN, so callers check
 * the text first.
 */
[[nodiscard]] double CLocaleStrtod(const char *text, char **end);

} // namespace loglib::internal
