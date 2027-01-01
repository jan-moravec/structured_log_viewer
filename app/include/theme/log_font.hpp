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

namespace logapp
{

struct LogFontChoice;

/**
 * @brief Returns the family of the included font. The first call loads its files.
 *
 * Needs a running QGuiApplication. A program without the resource file, as some tests are, gets the fixed-width font
 * of the system.
 */
[[nodiscard]] QString IncludedLogFontFamily();

/** @brief Returns the font that a theme names, or an empty name. */
[[nodiscard]] QString LogFontFamilyOf(const loglib::Theme &theme);

/** @brief Returns whether there is such a font on this system. The included one is always there. */
[[nodiscard]] bool IsFontInstalled(const QString &family);

/**
 * @brief Returns the font for log text. It never joins several characters into one symbol.
 *
 * The included font takes the place of a chosen font that is not installed.
 *
 * @param choice Wins over everything else.
 * @param theme A font that it names wins over the included one.
 * @param appFont The font of the menus, which already is the one of the theme if the theme names a font. It gives the
 * size unless the user chose one.
 */
[[nodiscard]] QFont ResolveLogFont(const LogFontChoice &choice, const loglib::Theme &theme, const QFont &appFont);

} // namespace logapp
