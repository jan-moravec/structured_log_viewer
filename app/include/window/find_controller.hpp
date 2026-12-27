/**
 * @brief Searches the selected tab for the text in the find bar.
 *
 * FindController connects the find bar of a window to the session and the view of the selected tab. It selects the next
 * or the previous match, counts all of them for the find bar, and marks them on the overview rail. The matches belong
 * to the session, so they are still there when the user comes back to a tab.
 */
#pragma once

#include "models/find_query.hpp"
#include "session/log_session.hpp"
#include "support/scoped_connections.hpp"

#include <QObject>
#include <QPointer>

class FindDock;
class LogSessionView;

/** @brief The search of one window. */
class FindController : public QObject
{
    Q_OBJECT

public:
    /** @brief Creates the search for a find bar. Both have the same parent and live as long as the window. */
    FindController(FindDock *dock, QObject *parent);

    /** @brief Searches a session and its view until the next call. */
    void Bind(LogSession *session, LogSessionView *view);

    /**
     * @brief Shows the find bar and puts the cursor into it, or closes it if the cursor is already there.
     *
     * So the same shortcut opens and closes the bar, and brings the user back to it from the table.
     */
    void Toggle();

    /**
     * @brief Goes to the next or to the previous match of the last search in the selected tab.
     *
     * This works without the find bar. If nothing was searched for yet, it shows the bar instead.
     */
    void Repeat(bool forward);

    /** @brief Whether the user is typing in the find bar, so that nothing should be put in front of it. */
    [[nodiscard]] bool HoldsFocus() const;

private:
    /** @brief Selects the next or the previous match, starting from the current row. Returns whether there is one. */
    bool SelectMatch(const FindQuery &query, bool forward);

    /** @brief Shows the number of matches and the position of the current row, and searches if that is not known. */
    void ShowMatchCount(const FindQuery &query);

    /** @brief Returns the matches that the session keeps, or null if a search is needed. */
    [[nodiscard]] const LogSession::FindMatchCache *Matches() const;

    /** @brief Goes through the shown rows, keeps the matches in the session and returns them. */
    const LogSession::FindMatchCache &CountMatches(const FindQuery &query);

    /** @brief Returns the position of the current row among the matches, starting with 1, or 0 if it is none. */
    [[nodiscard]] int PositionOfCurrentRow(const LogSession::FindMatchCache &matches) const;

    /** @brief Marks the known matches on the overview rail while the find bar is shown. */
    void MarkMatches();

    void ClearMatches();

    /** @brief Removes the marks from the rail. Those in the cells stay, because the search is still the same. */
    void ClearRailMarks();

    /** @brief Removes all marks, because the bar is closed or shows another tab. */
    void ClearMarks();

    FindDock *mDock = nullptr;
    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
    ScopedConnections mConnections;
};
