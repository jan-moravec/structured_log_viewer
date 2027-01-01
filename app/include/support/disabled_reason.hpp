/**
 * @brief Turns a command off and tells the user why.
 *
 * A menu entry that is gray without a word leaves the user guessing. SetDisabledReason puts the reason into the tooltip
 * and the status bar, and takes it away again when the command can be used. The parts of a main window use it for their
 * actions in place of QAction::setEnabled. A menu shows tooltips only after QMenu::setToolTipsVisible.
 */
#pragma once

#include <QString>

class QAction;

namespace logapp
{

/**
 * @brief Disables an action and shows the reason, or enables it if the reason is empty.
 *
 * The tooltip then has the reason in a second line, and the status bar shows only the reason. Set the normal texts of
 * the action while it is enabled, because enabling it brings back the ones it had before.
 */
void SetDisabledReason(QAction *action, const QString &reason);

/** @brief Returns the reason that was set last, or an empty text if the action was enabled since. */
[[nodiscard]] QString DisabledReason(const QAction *action);

} // namespace logapp
