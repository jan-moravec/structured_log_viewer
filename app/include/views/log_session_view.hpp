/**
 * @brief The view of one tab: the table of a session with what belongs around it.
 *
 * SessionTabs makes one for each session and puts it in a tab. It binds the widgets of this layer to the models of the
 * session.
 */
#pragma once

#include "views/tab_commands.hpp"
#include "views/tab_ui_state.hpp"

#include <QString>
#include <QWidget>

#include <cstddef>
#include <vector>

class QModelIndex;

namespace logapp
{

class ColumnView;
class GotoNavigator;
class LogSession;
class LevelCellDelegate;
class LogTableView;
class OverviewRailModel;
class OverviewRailWidget;
class ProgressStrip;
class TabNoticeArea;

/**
 * @brief The workspace of one tab, bound to one session.
 *
 * It puts the table, the overview rail, the notices and the progress strip together, and owns them as its children. The
 * session is borrowed, is the same for the whole life of the view and outlives it.
 */
class LogSessionView : public QWidget
{
    Q_OBJECT

public:
    /** @brief Creates the view of a session, with the theme of that session. The session is not owned. */
    explicit LogSessionView(LogSession &session, QWidget *parent = nullptr);
    ~LogSessionView() override;

    LogSessionView(const LogSessionView &) = delete;
    LogSessionView &operator=(const LogSessionView &) = delete;
    LogSessionView(LogSessionView &&) = delete;
    LogSessionView &operator=(LogSessionView &&) = delete;

    /** @brief The session of this view. */
    [[nodiscard]] LogSession *Session() const noexcept
    {
        return &mSession;
    }

    /** @brief Gives the buttons of this view their actions. Call it before the session has anything to say. */
    void SetCommands(const TabCommands &commands);

    /**
     * @brief Whether the table of a live stream scrolls to new rows.
     *
     * Each tab has its own value, so scrolling back in one does not stop another from following. A new stream turns it
     * on.
     */
    [[nodiscard]] bool FollowsNewest() const noexcept
    {
        return mFollowsNewest;
    }

    void SetFollowsNewest(bool follows) noexcept
    {
        mFollowsNewest = follows;
    }

    /** @brief What the panels of the window remember for this tab. */
    [[nodiscard]] TabUiState &UiState() noexcept
    {
        return mUiState;
    }

    /** @brief Returns the table of the log, which the view owns. */
    [[nodiscard]] LogTableView *TableView() const noexcept
    {
        return mTableView;
    }

    /** @brief Gives the view a page that covers the table while nothing is open, see TabNoticeArea::SetStartPage. */
    void SetStartPage(QWidget *page);

    /** @brief Gives the focus to what had it when the tab was last used, or to the start page of a new tab. */
    void TakeFocusBack();

    /** @brief Returns the overview rail, which the view owns. It is hidden until it is shown on the table. */
    [[nodiscard]] OverviewRailWidget *OverviewRail() const noexcept
    {
        return mOverviewRailWidget;
    }

    /** @brief Returns the model of the overview rail, which the view owns. */
    [[nodiscard]] OverviewRailModel *OverviewRailModelPtr() const noexcept
    {
        return mOverviewRailModel;
    }

    /**
     * @brief Shows or hides the overview rail of this tab.
     *
     * A shown rail sits in a margin of the table. A hidden one forgets its bars, so that changes of the rows cost
     * nothing.
     */
    void SetOverviewRailVisible(bool visible);

    /**
     * @brief Scrolls a row of the filter proxy to the middle of the table.
     *
     * It asks to stop following the newest rows. A row that does not exist is ignored.
     *
     * @param replaceSelection Whether the row also becomes the only selected one.
     */
    void ScrollToProxyRow(int proxyRow, bool replaceSelection);

    /** @brief Copies the whole value of the current cell, also if the table shows only a part of it. */
    void CopyCurrentCell() const;

    /** @brief Returns the position of a table row in the model of the session, or -1 if the index has no row. */
    [[nodiscard]] int SourceRowOf(const QModelIndex &row) const;

    /** @brief Returns the positions in the model of all rows that the table shows, or only of the selected ones. */
    [[nodiscard]] std::vector<std::size_t> SourceRows(bool selectionOnly) const;

    /** @brief The widths, order and visibility of the columns of the table. */
    [[nodiscard]] ColumnView &Columns() const noexcept
    {
        return *mColumns;
    }

    /** @brief Goes to lines, times, anchors and parse errors. */
    [[nodiscard]] GotoNavigator &Navigator() const noexcept
    {
        return *mNavigator;
    }

    /** @brief Scrolls to the newest row that the table shows. */
    void JumpToNewestRow();

    /** @brief The strip under the table for loading and exporting. */
    [[nodiscard]] ProgressStrip &Progress() const noexcept
    {
        return *mProgress;
    }

    /**
     * @brief Enables or disables the table and the overview rail. The progress strip stays enabled, so that the
     * operation of a tab in the background can still be canceled.
     */
    void SetContentEnabled(bool enabled);

    /** @brief Returns whether the table takes input. */
    [[nodiscard]] bool IsContentEnabled() const noexcept;

signals:
    /** @brief Emitted before the view scrolls to a row that the user chose, to stop following the newest rows. */
    void followTailDisengageRequested();

    /** @brief Asks the window to show a message for a short time. An empty one removes the current one. */
    void statusMessageRequested(const QString &message);

protected:
    void changeEvent(QEvent *event) override;

private:
    /** @brief Shows the overview rail if the preference asks for it and there is a log to draw. */
    void UpdateOverviewRail();

    /** @brief Creates the table, the rail and the layout and connects them. */
    void Initialise();

    /** @brief Follows the preferences and everything that decides which column shows level icons. */
    void ConnectAppearance();

    /** @brief Draws the icons of the level column if they are on, and only there. */
    void UpdateLevelColumn();

    /** @brief Applies the header colors of the theme. */
    void ApplyHeaderStyle();

    LogSession &mSession;
    TabUiState mUiState;
    bool mFollowsNewest = true;
    LogTableView *mTableView = nullptr;
    TabNoticeArea *mNotices = nullptr;
    ProgressStrip *mProgress = nullptr;
    OverviewRailModel *mOverviewRailModel = nullptr;
    OverviewRailWidget *mOverviewRailWidget = nullptr;

    // What the preference says. The rail is also hidden while the start page is shown.
    bool mWantsOverviewRail = false;

    // The action that turns the preference off, for the menu of the rail.
    QAction *mOverviewRailAction = nullptr;

    // Draws the level icons.
    LevelCellDelegate *mLevelCellDelegate = nullptr;

    // The column that has the level delegate, or -1.
    int mInstalledLevelDelegateColumn = -1;

    ColumnView *mColumns = nullptr;
    GotoNavigator *mNavigator = nullptr;
};

} // namespace logapp
