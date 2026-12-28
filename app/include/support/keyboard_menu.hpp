/**
 * @brief Opens the right-click menu of a list with the keyboard.
 *
 * The menu key and Shift+F10 stand for a right click. Not every platform turns both of them into a request for the
 * menu, and the current row can be out of view. The lists and tables of a window use this, so that their menus always
 * open at the current row.
 */
#pragma once

class QAbstractItemView;
class QEvent;

namespace logapp
{

/** @brief Whether an event asks for a menu with the keyboard, and so not at the position of the mouse. */
[[nodiscard]] bool IsMenuRequest(const QEvent *event);

/**
 * @brief Makes the menu key and Shift+F10 open the menu of a list at its current row.
 *
 * The list must show its menu on customContextMenuRequested. It gets the signal with a position in the current row.
 */
void OpenMenuWithKeys(QAbstractItemView *list);

} // namespace logapp
