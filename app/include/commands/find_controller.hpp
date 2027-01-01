/**
 * @brief Searches the selected tab for the text in the find bar.
 *
 * FindController connects the find bar of a window to the session and the view of the selected tab. It selects the next
 * or the previous match, counts all of them for the find bar, and marks them on the overview rail. The matches belong
 * to the session, so they are still there when the user comes back to a tab.
 *
 * While the user types, it selects the first match at or after the row where the search began.
 */
#pragma once

#include "models/find_query.hpp"
#include "session/find_matches.hpp"
#include "session/log_session.hpp"
#include "support/scoped_connections.hpp"

#include <QObject>
#include <QPersistentModelIndex>
#include <QPointer>

class QAction;
class QModelIndex;
class QWidget;

namespace logapp
{

class FindBar;
class FindMatcher;
class LogSessionView;

/** @brief The search of one window. */
class FindController : public QObject
{
    Q_OBJECT

public:
    /** @brief Creates the search for the find bar of a window, and the action that shows and hides the bar. */
    FindController(FindBar *bar, QWidget *window);

    /** @brief The action that shows and hides the bar. It is checked while the bar is open. */
    [[nodiscard]] QAction *ToggleAction() const noexcept
    {
        return mToggleAction;
    }

    /** @brief Searches a session and its view until the next call. The bar shows the last search of the session. */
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

    /** @brief Closes the bar. If the cursor was in it, the table gets the focus. */
    void Close();

    /** @brief Whether the find bar has the focus. */
    [[nodiscard]] bool HoldsFocus() const;

private:
    /** @brief Selects the next or the previous match, starting from the current row. Returns whether there is one. */
    bool SelectMatch(const FindQuery &query, bool forward);

    /**
     * @brief Selects the first match at or after the start of the search, or goes back there without a text.
     *
     * Call it after ShowMatchCount, which finds out whether there is a match.
     */
    void JumpWhileTyping(const FindQuery &query);

    /** @brief Selects the row of a cell and scrolls as far as needed to read the match in it. */
    void SelectCell(const QModelIndex &cell, const FindMatcher &matcher);

    /** @brief The next search while typing begins at this row of the table. */
    void StartSearchAt(const QModelIndex &row);

    /** @brief Returns the start of the search in the table, or an invalid index if the row is gone or hidden. */
    [[nodiscard]] QModelIndex SearchStart() const;

    /**
     * @brief Returns the current cell if its row is selected, and otherwise an invalid index.
     *
     * Qt makes the first row current when the table gets the focus. The user did not choose that row.
     */
    [[nodiscard]] QModelIndex ChosenRow() const;

    /** @brief Returns the first row that the user sees, where a search without a chosen row begins. */
    [[nodiscard]] QModelIndex FirstRowInView() const;

    /** @brief Shows the number of matches and the position of the current row, and searches if that is not known. */
    void ShowMatchCount(const FindQuery &query);

    /** @brief Returns the matches that the session keeps, or null if a search is needed. */
    [[nodiscard]] const FindMatches::Result *Matches() const;

    /** @brief Goes through the shown rows, keeps the matches in the session and returns them. */
    const FindMatches::Result &CountMatches(const FindQuery &query);

    /** @brief Returns the position of the current row among the matches, starting with 1, or 0 if it is none. */
    [[nodiscard]] int PositionOfCurrentRow(const FindMatches::Result &matches) const;

    /** @brief Marks the known matches on the overview rail while the find bar is shown. */
    void MarkMatches();

    void ClearMatches();

    /** @brief Removes the marks from the rail. Those in the cells stay, because the search is still the same. */
    void ClearRailMarks();

    /** @brief Removes all marks, because the bar is closed or shows another tab. */
    void ClearMarks();

    FindBar *mBar;
    QAction *mToggleAction;
    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
    ScopedConnections mConnections;

    /** @brief A row of the model, because its number in the table changes with sorting, filters and new rows. */
    QPersistentModelIndex mSearchStart;

    /** @brief Set while typing selects a row, which does not move the start of the search. */
    bool mSelectingWhileTyping = false;
};

} // namespace logapp
