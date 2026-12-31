/**
 * @brief Prepares the list of recent sessions for the user.
 *
 * SessionStore lists the sessions that were saved. The Recent Sessions menu and the start page of an empty tab
 * show them with these functions, so that both name them the same way and leave out the same entries.
 */
#pragma once

#include "session/saved_window.hpp"

#include <QList>
#include <QString>

namespace logapp
{

/** @brief Leaves out older entries of a live source. Two tabs can follow the same file, and each is saved. */
[[nodiscard]] QList<RecentSession> OnePerLiveSource(const QList<RecentSession> &entries);

/** @brief The name of the source. It says when the source is live, because an icon alone does not say enough. */
[[nodiscard]] QString RecentSessionName(const RecentSession &entry);

/**
 * @brief Whether the main file of the session is gone.
 *
 * It says no for an address, and for a file on another computer, because looking for that one can take long.
 */
[[nodiscard]] bool IsFileMissing(const RecentSession &entry);

} // namespace logapp
