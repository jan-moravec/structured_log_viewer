/**
 * @brief Adds the shortcuts of the actions of a window to their tooltips.
 */
#pragma once

class QWidget;

namespace logapp
{

/**
 * @brief Completes the tooltips of all actions of a window, and shows them in the status bar too.
 *
 * Call it once after all actions exist. An action without a tooltip gets its text.
 */
void AddActionHints(const QWidget &window);

} // namespace logapp
