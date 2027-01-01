/**
 * @brief Adds the shortcuts of the actions of a window to their tooltips, and shows the tooltips in the menus.
 */
#pragma once

class QWidget;

namespace logapp
{

/**
 * @brief Completes the tooltips of all actions of a window, and shows them in its menus and in the status bar too.
 *
 * The menus need them, because the tooltip also says why an entry is off.
 *
 * Call it once after all actions exist. An action without a tooltip gets its text.
 */
void AddActionHints(const QWidget &window);

} // namespace logapp
