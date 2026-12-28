/**
 * @brief How the menus and lists show the colors that an anchor can have.
 *
 * The Anchors menu, the menu of a row and the menu of the Anchors panel offer the same colors. They get the entries
 * from here, so that they have the same names and the same colored squares.
 */
#pragma once

#include <QIcon>
#include <QList>

#include <cstdint>
#include <optional>

class QAction;
class QMenu;
class ThemeControl;

namespace logapp
{

/** @brief Draws a square in an anchor color of the active theme. Returns an empty icon without a theme. */
[[nodiscard]] QIcon AnchorColorIcon(const ThemeControl *theme, std::uint8_t color, int size);

/**
 * @brief Adds an entry for each anchor color to a menu.
 *
 * @param current The color that gets the check mark.
 * @return The entries in the order of the colors. They do nothing until the caller connects them.
 */
QList<QAction *> AppendAnchorColors(QMenu *menu, const ThemeControl *theme, std::optional<std::uint8_t> current);

} // namespace logapp
