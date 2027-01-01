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
    /**
     * @brief Creates the view of a session, with the theme of that session.
     * @param session Session to borrow for the view's lifetime.
     * @param parent Parent widget.
     */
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

    /**
     * @brief Returns the owned log table view.
     * @return A non-null child of this view.
     */
    [[nodiscard]] LogTableView *TableView() const noexcept
    {
        return mTableView;
    }

    /** @brief Gives the view a page that covers the table while nothing is open, see TabNoticeArea::SetStartPage. */
    void SetStartPage(QWidget *page);

    /** @brief Gives the focus to what had it when the tab was last used, or to the start page of a new tab. */
    void TakeFocusBack();

    /**
     * @brief Returns the owned overview rail widget.
     * @return A non-null widget that is hidden until attached and shown.
     */
    [[nodiscard]] OverviewRailWidget *OverviewRail() const noexcept
    {
        return mOverviewRailWidget;
    }

    /**
     * @brief Returns the owned overview rail model.
     * @return A non-null model used by `OverviewRail()`.
     */
    [[nodiscard]] OverviewRailModel *OverviewRailModelPtr() const noexcept
    {
        return mOverviewRailModel;
    }

    /**
     * @brief Attaches or detaches this view's overview rail on its table.
     *
     * A visible rail is reparented into the table's reserved viewport
     * margin. A hidden rail is reparented onto this view, hidden, and
     * its bucket vector is cleared so proxy signals skip rebuilds.
     *
     * @param visible Whether the rail should be attached and shown.
     */
    void SetOverviewRailVisible(bool visible);

    /**
     * @brief Centers a filter-proxy row in the table.
     * @param proxyRow Filter-proxy row index.
     * @param replaceSelection Whether to replace the current selection with the row.
     *
     * Valid navigation emits `followTailDisengageRequested()`.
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

    /** @brief Scrolls the viewport to the newest visible row. */
    void JumpToNewestRow();

    /** @brief The strip under the table for loading and exporting. */
    [[nodiscard]] ProgressStrip &Progress() const noexcept
    {
        return *mProgress;
    }

    /**
     * @brief Enables or disables the table and overview rail without affecting the progress strip.
     * @param enabled Whether table and rail interaction is allowed.
     *
     * The progress strip and its Cancel control stay enabled so a
     * background tab can cancel its own operation.
     */
    void SetContentEnabled(bool enabled);

    /**
     * @brief Reports whether the table content is enabled.
     * @return `true` when the table accepts interaction.
     */
    [[nodiscard]] bool IsContentEnabled() const noexcept;

signals:
    /** @brief Emitted before explicit proxy-row navigation scrolls the view. */
    void followTailDisengageRequested();

    /**
     * @brief Requests presentation of a transient status message. An empty message removes the current one.
     * @param message Message to present.
     */
    void statusMessageRequested(const QString &message);

protected:
    void changeEvent(QEvent *event) override;

private:
    /** @brief Shows the overview rail if the preference asks for it and there is a log to draw. */
    void UpdateOverviewRail();

    /** @brief Creates and wires the table, rail, and layout. */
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

    // Column carrying the level delegate, or -1 when detached.
    int mInstalledLevelDelegateColumn = -1;

    ColumnView *mColumns = nullptr;
    GotoNavigator *mNavigator = nullptr;
};

} // namespace logapp
