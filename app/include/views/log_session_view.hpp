#pragma once

#include "views/tab_ui_state.hpp"

#include <QPointer>
#include <QString>
#include <QWidget>

#include <cstddef>
#include <vector>

class ColumnView;
class GotoNavigator;
class LogSession;
class LevelCellDelegate;
class LogTableView;
class MergedLogsNotice;
class NoRowsNotice;
class OpenFailureStrip;
class OverviewRailModel;
class OverviewRailWidget;
class QLabel;
class QModelIndex;
class QProgressBar;
class QPushButton;
class QVBoxLayout;
class QWidget;

/**
 * @brief Per-tab workspace bound to one `LogSession`.
 *
 * The view owns its table, overview rail model, overview rail widget,
 * and progress widgets through Qt parentage. The bound session is
 * borrowed and is not replaced during the view's lifetime.
 */
class LogSessionView : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief Creates the view of a session, with the theme of that session.
     * @param session Session to borrow for the view's lifetime; must not be null.
     * @param parent Parent widget.
     */
    explicit LogSessionView(LogSession *session, QWidget *parent = nullptr);
    ~LogSessionView() override;

    LogSessionView(const LogSessionView &) = delete;
    LogSessionView &operator=(const LogSessionView &) = delete;
    LogSessionView(LogSessionView &&) = delete;
    LogSessionView &operator=(LogSessionView &&) = delete;

    /**
     * @brief Returns the session bound to this view.
     * @return The borrowed session, or `nullptr` after it is destroyed.
     */
    [[nodiscard]] LogSession *Session() const noexcept;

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

    /**
     * @brief Gives the view a page that covers the table while nothing is open.
     *
     * The view owns the page from now on and shows it whenever the table says so, see LogTableView::ShowsStartPage.
     * The page has to pass the focus on to one of its widgets. The headers stay visible, because a loaded
     * configuration can have columns before it has a log.
     */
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

    /**
     * @brief Shows the per-tab operation progress strip.
     * @param label Operation label.
     * @param percent Progress from 0 through 100, or a negative value for indeterminate mode.
     */
    void ShowOperationProgress(const QString &label, int percent);

    /**
     * @brief Updates the visible operation progress strip.
     * @param label Operation label.
     * @param percent Progress from 0 through 100, or a negative value for indeterminate mode.
     *
     * The call is a no-op while the strip is hidden.
     */
    void UpdateOperationProgress(const QString &label, int percent);

    /** @brief Hides and resets the per-tab progress strip. */
    void HideOperationProgress();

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

    /**
     * @brief Reports whether the progress strip has been shown.
     * @return True when the strip is not explicitly hidden.
     */
    [[nodiscard]] bool IsOperationProgressVisible() const noexcept;

    /**
     * @brief Returns the progress strip's Cancel button.
     * @return The button after the strip is created, or `nullptr`.
     */
    [[nodiscard]] QPushButton *ProgressCancelButton() const noexcept
    {
        return mProgressCancelButton;
    }

    /** @brief Keeps the start page over the rows of the table. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /** @brief The user wants to hide the overview rail, which is a preference for all tabs. */
    void hideOverviewRailRequested();

    /** @brief The user wants to remove all filters, from the notice that they hide every row. */
    void clearFiltersRequested();

    /** @brief The user wants to see the advanced filter, from the same notice. */
    void advancedFilterRequested();

    /** @brief Emitted before explicit proxy-row navigation scrolls the view. */
    void followTailDisengageRequested();

    /**
     * @brief Requests presentation of a transient status message. An empty message removes the current one.
     * @param message Message to present.
     */
    void statusMessageRequested(const QString &message);

    /** @brief Emitted when the progress strip's Cancel button is clicked. */
    void progressCancelRequested();

    /** @brief The user wants the network stream of this tab to listen. */
    void startListeningRequested();

    /** @brief The user wants to change where the network stream of this tab listens. */
    void changeAddressRequested();

    /** @brief The user wants to open another file, from the strip about a log that could not be opened. */
    void openAnotherFileRequested();

    /** @brief The user wants another address for a network stream that could not start, from the same strip. */
    void changeFailedAddressRequested();

    /** @brief The user wants a tab for each of the logs that the table holds. */
    void separateTabsRequested();

    /** @brief The user wants to add a regex template, from the same strip. */
    void regexTemplatesRequested();

protected:
    void changeEvent(QEvent *event) override;

private:
    /** @brief Shows the line about several logs while the session offers separate tabs. */
    void UpdateMergedLogsNotice();

    MergedLogsNotice *mMergedLogsNotice = nullptr;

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

    QPointer<LogSession> mSession;
    TabUiState mUiState;
    bool mFollowsNewest = true;
    LogTableView *mTableView = nullptr;
    OverviewRailModel *mOverviewRailModel = nullptr;
    OverviewRailWidget *mOverviewRailWidget = nullptr;
    QVBoxLayout *mLayout = nullptr;

    // What the preference says. The rail is also hidden while the start page is shown.
    bool mWantsOverviewRail = false;

    // Draws the level icons.
    LevelCellDelegate *mLevelCellDelegate = nullptr;

    // Column carrying the level delegate, or -1 when detached.
    int mInstalledLevelDelegateColumn = -1;

    ColumnView *mColumns = nullptr;
    GotoNavigator *mNavigator = nullptr;

    // Lazily-created per-tab progress widgets.
    QWidget *mProgressStrip = nullptr;
    QLabel *mProgressLabel = nullptr;
    QProgressBar *mProgressBar = nullptr;
    QPushButton *mProgressCancelButton = nullptr;

    /** @brief Shows the notice while the log has rows and the filter shows none of them. */
    void UpdateNoRowsNotice();

    /** @brief Null until the filter hides every row for the first time. */
    NoRowsNotice *mNoRowsNotice = nullptr;

    /** @brief Creates the progress strip on first use. */
    void EnsureProgressStrip();

    /** @brief Shows a strip above the table while the session has a network stream that can be started. */
    void UpdateListenStrip();

    /** @brief Creates that strip on first use. */
    void EnsureListenStrip();

    /** @brief Shows the logs that the session could not open. */
    void UpdateOpenFailures();

    /** @brief Shows or hides the start page. The focus moves between the page and the table, so it is never covered. */
    void UpdateStartPage();

    void PlaceStartPage();

    QWidget *mStartPage = nullptr;

    /** @brief What has the focus in the place of the table or the start page while an operation disables the table. */
    QPointer<QWidget> mFocusDuringOperation;

    /** @brief Null until a log could not be opened. */
    OpenFailureStrip *mFailureStrip = nullptr;

    QWidget *mListenStrip = nullptr;
    QLabel *mListenLabel = nullptr;
};
