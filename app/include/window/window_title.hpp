/**
 * @brief The title of a window: the source of the selected tab, how many lines it has, and the name of the app.
 */
#pragma once

#include <QString>

class QWidget;

namespace logapp
{

class LogSession;

/**
 * @brief Returns the title of a window that shows a session.
 *
 * It ends with the placeholder that Qt replaces with a mark while there are unsaved changes.
 */
[[nodiscard]] QString WindowTitle(const LogSession &session);

/** @brief Gives a window the title for a session. If the session shows a file, the window also gets its path. */
void ShowWindowTitle(QWidget &window, const LogSession &session);

} // namespace logapp
