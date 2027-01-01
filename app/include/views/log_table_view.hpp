/**
 * @brief The table of a log.
 *
 * It is a QTableView on the filter proxy of a session that adds what a log needs: it keeps the place of the reader
 * while rows arrive, says when the user scrolls away from the newest rows, counts the new ones on a button, has room
 * for the overview rail, and frames the current row. LogSessionView owns it.
 */
#pragma once

#include "models/anchor_manager.hpp"
#include "models/find_matcher.hpp"
#include "views/column_width_scaler.hpp"
#include "views/jump_to_tail_pill.hpp"

#include <QFont>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QList>
#include <QMargins>
#include <QMetaObject>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QStyleOptionHeader>
#include <QTableView>

#include <functional>
#include <optional>
#include <vector>

namespace logapp
{

class LogCellDelegate;

class LogTableView : public QTableView
{
    Q_OBJECT

public:
    /** @brief The end of the table where the newest rows are. It is the top if the newest rows are shown first. */
    enum class TailEdge
    {
        Bottom,
        Top,
    };

    explicit LogTableView(QWidget *parent = nullptr);

    void keyPressEvent(QKeyEvent *event) override;

    /**
     * @brief Scrolls only as far as needed to read a match in a cell.
     *
     * A row that is fully visible stays where it is, and otherwise it lands in the middle. Sideways the table moves
     * only if the first match in the cell cannot be seen, and by as little as possible, so that the time stays in view.
     */
    void ShowMatch(const QModelIndex &cell, const FindMatcher &matcher);

    /** @brief Also follows changes of the rows of the new model, to keep the place of the reader. */
    void setModel(QAbstractItemModel *model) override;

    /**
     * @brief Sets the end where the newest rows are. It looks at the scroll position again even for the same end,
     * which also takes over a scroll by the program.
     */
    void SetTailEdge(TailEdge edge);

    [[nodiscard]] TailEdge GetTailEdge() const noexcept;

    /**
     * @brief Sets the check that decides whether an empty table may be covered by the start page.
     *
     * The table sees only rows, so it cannot tell a blank session from a log without valid rows or a filter that hides
     * every row. Without a check, ShowsStartPage is true whenever there are no rows.
     */
    void SetStartPageCondition(std::function<bool()> condition);

    /** @brief Marks what a search finds in the cells. A matcher without a search removes the marks. */
    void SetFindMatcher(const FindMatcher &matcher);

    /**
     * @brief Shows the cells in a font of their own. Until then they use the font of the table.
     *
     * The rows and columns grow and shrink with the letters, and the table stays at the same rows. The headers
     * and the overview rail keep the font of the table.
     *
     * @param followsTail Whether the newest row stays in view even if all rows fit into the table so far. Otherwise
     * such a table stays at its first row.
     * @param zoom How much larger than usual the rows are. It is only needed for small letters, because large ones make
     * the rows higher anyway.
     */
    void SetCellFont(const QFont &cellFont, bool followsTail, qreal zoom = 1.0);

    /**
     * @brief Makes the rows just high enough for the letters, or as high as the style wants them.
     *
     * The table stays at the same rows, as after SetCellFont.
     *
     * @param followsTail As for SetCellFont.
     */
    void SetCompactRows(bool compact, bool followsTail);

    [[nodiscard]] bool CompactRows() const noexcept;

    /**
     * @brief Returns the first cell of a row that the user can see. If all columns are hidden, it is the cell of the
     * first column. Returns an invalid index if there is no such row.
     *
     * Qt does not scroll to a cell in a hidden column, so a jump to a row needs this one.
     */
    [[nodiscard]] QModelIndex FirstShownCell(int row) const;

    /**
     * @brief Returns whether nothing is open, so that the start page belongs in the place of the rows.
     */
    [[nodiscard]] bool ShowsStartPage() const;

    /** @brief Sets the anchors that the view reads and changes. Without them it has no anchors. They are not owned. */
    void SetAnchorManager(AnchorManager *anchors) noexcept;

    /** @brief Returns the keys of the anchors of all selected rows. Empty without a LogModel under the proxies. */
    [[nodiscard]] std::vector<AnchorManager::Key> AnchorKeysForSelection() const;

    /**
     * @brief Stops or resumes counting new rows. The window stops it while it follows the newest rows. Stopping also
     * drops the count.
     */
    void SetPendingNewRowsSuppressed(bool suppressed);

    [[nodiscard]] bool PendingNewRowsSuppressed() const noexcept
    {
        return mPendingNewRowsSuppressed;
    }

    /** @brief Drops the count of new rows and hides the button, also if the view could not scroll to the newest row. */
    void AcknowledgePendingNewRows();

    /**
     * @brief Puts the overview rail in a margin at the right of the table, or takes it away for null.
     *
     * The rail becomes a child of the table. A rail that is taken away is hidden and not deleted.
     */
    void AttachOverviewRail(QWidget *rail);

    /** @brief Returns the overview rail on the table, or null. */
    [[nodiscard]] QWidget *OverviewRail() const noexcept
    {
        return mOverviewRail.data();
    }

    /** @brief Returns the width of the margin for the rail, which is 0 without one. */
    [[nodiscard]] int ReservedRightMargin() const noexcept
    {
        return mReservedRightMargin;
    }

    /**
     * @brief Counts the next change of the scroll position as one by the user. The rail calls it before it scrolls the
     * table for the mouse wheel.
     */
    void AttributeNextScrollToUser() noexcept
    {
        mNextValueChangeIsUser = true;
    }

    /** @brief Takes that back, if no change of the position follows. */
    void ClearNextScrollUserAttribution() noexcept
    {
        mNextValueChangeIsUser = false;
    }

    /** @brief Takes over a new width of the rail. Call it after the rail changed its width. */
    void RefreshOverviewRailMargin();

public slots:
    void CopySelectedRowsToClipboard();

    /** @brief Anchors all selected rows with a color, or changes the color of their anchors. */
    void AnchorSelection(int colorIndex);

signals:
    /** @brief Emitted when the user scrolls away from the newest rows. A scroll by the program does not count. */
    void userScrolledAwayFromTail();

    /** @brief Emitted when the user scrolls back to the newest rows. */
    void userScrolledToTail();

    /** @brief The user pressed Enter to see all fields of the current row. */
    void detailsRequested(const QModelIndex &row);

    /** @brief Emitted when the user clicks the button with the count of new rows. */
    void jumpToTailRequested();

protected:
    /** @brief Draws a frame around the current row. */
    void paintEvent(QPaintEvent *event) override;

    /** @brief Also paints the whole rows again, because the frame goes around them. */
    void currentChanged(const QModelIndex &current, const QModelIndex &previous) override;

    /** @brief Counts a scroll with the wheel as one by the user. */
    void wheelEvent(QWheelEvent *event) override;

    /** @brief Also places the overview rail again. */
    void resizeEvent(QResizeEvent *event) override;

    /** @brief Gives the delegates the font of the cells. */
    void initViewItemOption(QStyleOptionViewItem *option) const override;

    /**
     * @brief Takes over the width of the rail and the height of the rows after a change of the style, the screen or
     * the font.
     */
    void changeEvent(QEvent *event) override;

    /** @brief Reserves the margin of the rail again, which the base class removes each time. */
    void updateGeometries() override;

    /** @brief Ignores the resize of the viewport that reserving the margin causes, which would remove it again. */
    bool viewportEvent(QEvent *event) override;

    /** @brief Places the button again when the viewport changes its size. */
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    /**
     * @brief Draws a frame around the current row. The selection color alone is hard to see in some themes, and the
     * current row need not be selected.
     */
    void PaintCurrentRowFrame();

    /** @brief Takes over the width of the rail and gives it the height of the viewport. */
    void UpdateOverviewRailGeometry();

    /** @brief Returns the width that a rail wants, also for one with a fixed width. */
    [[nodiscard]] static int ResolvedRailWidth(const QWidget *rail);

    /**
     * @brief Makes the rows as high as the font of the cells needs. Rows that are not compact are also at least as high
     * as the style wants them.
     */
    void UpdateRowHeight();

    /** @brief Runs a change of the sizes of the table, after which it shows the same rows as before. */
    void KeepingPlace(bool followsTail, const std::function<void()> &change);

    void OnVerticalScrollValueChanged(int value);

    /**
     * @brief Sees whether the view is still at the newest rows after the range of the scroll bar changed. It emits
     * nothing, because the user did not scroll.
     */
    void OnVerticalScrollRangeChanged(int min, int max);

    /** @brief Keep the place of the reader while rows are added above, which happens only if the newest rows are first.
     */
    void OnRowsAboutToBeInserted(const QModelIndex &parent, int first, int last);
    void OnRowsInserted(const QModelIndex &parent, int first, int last);
    void OnLayoutAboutToBeChanged();
    void OnLayoutChanged();

    [[nodiscard]] bool ComputeAtTailEdge(int value) const;

    void SaveAnchorIfShouldPreserve();
    void RestoreAnchorIfSaved();

    /** @brief Puts the button in the middle of the edge where the new rows arrive. */
    void PositionTailPill();

    /** @brief Drops the count of new rows and hides the button. */
    void ResetPendingNewRows();

    TailEdge mTailEdge = TailEdge::Bottom;

    /** @brief Whether the view is scrolled to the newest rows. */
    bool mAtTailEdge = true;

    /** @brief Set before a scroll by the user and used up by the next change of the position. */
    bool mNextValueChangeIsUser = false;

    /** @brief The row at the top before rows are added. Qt keeps it pointing at the same record. */
    QPersistentModelIndex mPreservedAnchor;

    /** @brief How far the top of that row was from the top of the viewport, in pixels. */
    int mPreservedAnchorOffsetPx = 0;

    /** @brief Whether such a row was saved. */
    bool mAnchorIsSaved = false;

    /** @brief The connections to the current model. */
    QList<QMetaObject::Connection> mModelConnections;

    /** @brief The anchors, or null. Not owned. */
    AnchorManager *mAnchors = nullptr;

    /**
     * @brief Decides whether the start page may be shown. Empty when only the row count matters.
     */
    std::function<bool()> mStartPageCondition;

    /** @brief The button with the count of new rows, on the viewport. */
    QPointer<JumpToTailPill> mTailPill;

    /** @brief Paints the cells, except for those of a level column with icons. */
    LogCellDelegate *mCellDelegate = nullptr;

    /** @brief The font of the cells. Empty as long as they use the font of the table. */
    std::optional<QFont> mCellFont;
    bool mCompactRows = false;

    /** @brief How much larger than usual the rows are. */
    qreal mZoom = 1.0;

    ColumnWidthScaler mColumnWidths{this};

    /** @brief How many rows that the filter shows have arrived while the user was looking elsewhere. */
    int mPendingNewRows = 0;

    /** @brief Set while the window follows the newest rows, so that rows that arrive are not counted. */
    bool mPendingNewRowsSuppressed = false;

    /** @brief The overview rail on the table, or null. */
    QPointer<QWidget> mOverviewRail;

    /** @brief The width of the margin for the rail. The scroll bar has its own room, beside it. */
    int mReservedRightMargin = 0;

    /** @brief Set while the margin is reserved, see viewportEvent. */
    bool mApplyingRailMargin = false;
};

} // namespace logapp
