/**
 * @brief The palette of a theme.
 *
 * The program puts it on the standard palette of its style, so that the roles that a theme does not name fit the
 * style. ThemeStyle puts it on an empty palette, to take the colors that rows and icons need.
 */
#pragma once

#include <QPalette>

namespace loglib
{
struct Theme;
} // namespace loglib

namespace logapp
{

/**
 * @brief Returns the base palette with the colors of a theme put on it.
 *
 * A color that the theme leaves out has a default that fits its light or dark kind, so that no text takes the color of
 * the desktop on a surface of the theme.
 */
[[nodiscard]] QPalette ThemePalette(const loglib::Theme &theme, const QPalette &base);

} // namespace logapp
