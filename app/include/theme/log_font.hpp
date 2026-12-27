/**
 * @brief The font of all log text, and the font files that come with the program.
 *
 * Logs are easier to read in a fixed-width font in which similar letters such as l, I and 1 look different. Not every
 * system has one, so the program brings Roboto Mono along and logs look the same everywhere.
 *
 * ThemeControl uses these functions to work out the font again whenever something it depends on changes. Widgets take
 * the result from there.
 */
#pragma once

#include <QFont>
#include <QString>

namespace loglib
{
struct Theme;
} // namespace loglib

namespace log_font
{

/**
 * @brief Returns the family of the included font. The first call loads its files.
 *
 * Needs a running QGuiApplication. A program without the resource file, as some tests are, gets the fixed-width font
 * of the system.
 */
[[nodiscard]] QString IncludedFamily();

/**
 * @brief Returns the font for log text. It never joins several characters into one symbol.
 * @param theme A font that it names wins over the included one.
 * @param appFont The font of the menus, which already is the one of the theme if the theme names a font. It gives the
 * size.
 */
[[nodiscard]] QFont Resolve(const loglib::Theme &theme, const QFont &appFont);

} // namespace log_font
