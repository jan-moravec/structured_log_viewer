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

class LogCellDelegate;

/**
 * @brief The column headers of the log table.
 *
 * A text that does not fit ends with an ellipsis, and the icon stays. An icon without any text is in the center, like
 * the level icons below it. The level column has an icon of its own, so its funnel is drawn after the text. It also
 * tells which widths the user chose, which the signals of QHeaderView do not say.
 */
class LogHeaderView : public QHeaderView
{
    Q_OBJECT

public:
    explicit LogHeaderView(Qt::Orientation orientation, QWidget *parent = nullptr);

    /** @brief Centers the icon if there is no text. By default it would be at the edge of the section. */
    static void CenterIconAlignmentForIconOnlySection(QStyleOptionHeader *option);

signals:
    /** @brief The user gave a column another width, by dragging its border or with a double-click on it. */
    void widthChosen(int column);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void initStyleOptionForIndex(QStyleOptionHeader *option, int logicalIndex) const override;
    void paintSection(QPainter *painter, const QRect &rect, int logicalIndex) const override;
    [[nodiscard]] QSize sectionSizeFromContents(int logicalIndex) const override;

private:
    /** @brief The funnel to draw after the text. It is null for most columns. */
    [[nodiscard]] QIcon FunnelOf(int logicalIndex) const;

    /** @brief Where the icon and the text of a section are. The arrow of a sorted column is outside. */
    [[nodiscard]] QRect LabelArea(QStyleOptionHeader option, const QRect &section) const;

    /** @brief Whether the label has room for the usual icon and the funnel. */
    [[nodiscard]] bool HasRoomForFunnel(const QRect &label) const;

    [[nodiscard]] int IconSize() const;
    [[nodiscard]] int Margin() const;

    /** @brief The widths of all columns, as they are now. */
    [[nodiscard]] std::vector<int> Widths() const;

    /**
     * @brief Reports the columns whose width differs from the given one.
     *
     * The last shown column is left out, because it follows the others.
     */
    void ReportChangedWidths(const std::vector<int> &before);

    /** @brief The widths at the last press of a mouse button. Empty if the press moved a column. */
    std::vector<int> mWidthsAtPress;
};

class LogTableView : public QTableView
{
    Q_OBJECT

public:
    /// Which scrollbar edge represents the "tail" (newest line). `Bottom`
    /// is the default append-at-bottom orientation; `Top` mirrors the
    /// layout when **Show newest lines first** is enabled.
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

    /// Override so the view can wire its own structural-change hooks
    /// onto whichever model is attached (used by the reading-position
    /// preservation path -- see `userScrolledAwayFromTail`).
    void setModel(QAbstractItemModel *model) override;

    /// Switch which scrollbar edge is treated as the tail. Always
    /// re-evaluates `mAtTailEdge` against the current scrollbar
    /// position, even when `edge == mTailEdge`: callers rely on the
    /// re-seed to recover from preceding programmatic scrollbar
    /// mutations that the `valueChanged` state machine ignored.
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

    /// Non-owning. Required for the anchor slots and helpers to do
    /// anything; without it they're inert (keeps legacy two-arg test
    /// fixtures working).
    void SetAnchorManager(AnchorManager *anchors) noexcept;

    /// `(locator, lineId)` for every selected row. Walks the proxy
    /// chain down to `LogModel`; empty when no `LogModel` is reachable.
    [[nodiscard]] std::vector<AnchorManager::Key> AnchorKeysForSelection() const;

    /// Suppress pending-new-rows counting. `MainWindow` mirrors
    /// `actionFollowTail` into this flag so the pill never flashes
    /// during the at-tail-with-Follow-engaged steady state, where
    /// Qt's signal ordering can briefly drop `mAtTailEdge` between
    /// the row insert and the follow-up scroll-back. Engaging
    /// suppression also clears any pending tally.
    void SetPendingNewRowsSuppressed(bool suppressed);

    [[nodiscard]] bool PendingNewRowsSuppressed() const noexcept
    {
        return mPendingNewRowsSuppressed;
    }

    /// Zero the running counter and fade the pill out. Called from
    /// the pill-click handler so the announcement clears even when
    /// the resulting scroll lands short of the visual tail (custom
    /// sort placing source-newest in the middle of the proxy, or
    /// the filtered fallback snapping to the proxy tail without
    /// crossing `maximum`).
    void AcknowledgePendingNewRows();

    /// Reserve the right viewport margin for an overview rail
    /// widget. Passing nullptr detaches the current rail and
    /// reclaims the strip. When @p rail is non-null it is
    /// reparented to `this` and positioned in the reserved margin;
    /// ownership stays with the caller (detached rails are hidden,
    /// not deleted).
    ///
    /// `QTableView::updateGeometries()` unconditionally resets the
    /// right margin to zero on every layout pass. `updateGeometries`
    /// is overridden here to re-apply `mReservedRightMargin` after
    /// the base call, so the rail's slot survives every implicit
    /// re-layout (row insert, column change, viewport show).
    void AttachOverviewRail(QWidget *rail);

    /// Currently-attached overview rail (nullptr when detached).
    /// Non-owning.
    [[nodiscard]] QWidget *OverviewRail() const noexcept
    {
        return mOverviewRail.data();
    }

    /// Current reserved right-margin width in device-independent
    /// px (0 when no rail is attached). Exposed for tests.
    [[nodiscard]] int ReservedRightMargin() const noexcept
    {
        return mReservedRightMargin;
    }

    /// Mark the next scrollbar `valueChanged` as user-initiated so
    /// `userScrolled{To,AwayFrom}Tail` can fire. Used by
    /// `OverviewRailWidget::wheelEvent`, which forwards the wheel
    /// directly to the scrollbar and bypasses the usual
    /// `LogTableView::wheelEvent` attribution path.
    void AttributeNextScrollToUser() noexcept
    {
        mNextValueChangeIsUser = true;
    }

    /// Clear the user-attribution flag when the caller can confirm
    /// no `valueChanged` will follow (e.g. scrollbar pinned at the
    /// edge). Without this, the flag would linger and misattribute
    /// the next — possibly programmatic — value change, spuriously
    /// disengaging Follow newest.
    void ClearNextScrollUserAttribution() noexcept
    {
        mNextValueChangeIsUser = false;
    }

    /// Re-read the attached rail's `sizeHint().width()` into
    /// `mReservedRightMargin` and re-run geometry. Call after
    /// `OverviewRailWidget::SetWidthMode` so the viewport margin
    /// tracks the new preset. No-op when no rail is attached.
    void RefreshOverviewRailMargin();

public slots:
    void CopySelectedRowsToClipboard();

    /// Anchor every selected row at slot @p colorIndex (adds or
    /// recolours). No-op when nothing is wired or selected.
    void AnchorSelection(int colorIndex);

signals:
    /// User manually scrolled away from the configured tail edge.
    /// Wired to `MainWindow` to auto-disengage Follow newest.
    /// Programmatic value changes (`scrollTo`, `endInsertRows`
    /// clamping, our own anchor restore) are filtered out so they
    /// cannot disengage Follow newest on their own.
    void userScrolledAwayFromTail();

    /// User manually scrolled back to the tail edge. Wired to
    /// `MainWindow` to auto-re-engage Follow newest. Same user-input
    /// filter as `userScrolledAwayFromTail`.
    void userScrolledToTail();

    /** @brief The user pressed Enter to see all fields of the current row. */
    void detailsRequested(const QModelIndex &row);

    /// User clicked the floating "jump to newest" pill. Forwarded
    /// to `MainWindow`, which owns the proxy-aware scroll and the
    /// Follow re-engage; the view stays ignorant of both.
    void jumpToTailRequested();

protected:
    /** @brief Draws a frame around the current row. */
    void paintEvent(QPaintEvent *event) override;

    /** @brief Also paints the whole rows again, because the frame goes around them. */
    void currentChanged(const QModelIndex &current, const QModelIndex &previous) override;

    /// Mark the next `valueChanged` as user-initiated.
    void wheelEvent(QWheelEvent *event) override;

    /// Repositions the overview rail (if attached) and forwards
    /// to the base class for the standard scroll-area layout.
    void resizeEvent(QResizeEvent *event) override;

    /** @brief Gives the delegates the font of the cells. */
    void initViewItemOption(QStyleOptionViewItem *option) const override;

    /// Refreshes the reserved right margin on style / screen /
    /// font changes so a DPI-fluent rail resizes with the
    /// platform's scrollbar extent. The height of the rows also
    /// depends on the style.
    void changeEvent(QEvent *event) override;

    /// Re-applies our reserved right margin after the base's
    /// `updateGeometries()` resets it to zero. Without this the
    /// rail's slot would be wiped on every row insert or column
    /// change.
    void updateGeometries() override;

    /// Suppresses the viewport `Resize` event our own
    /// `setViewportMargins()` call triggers during rail-margin
    /// re-application. Breaks the recursion that would otherwise
    /// wipe the margin back to zero.
    bool viewportEvent(QEvent *event) override;

    /// Watches the viewport for resize events so the floating pill
    /// stays glued to the tail-side edge without subclassing the
    /// viewport.
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    /**
     * @brief Draws a frame around the current row. The selection color alone is hard to see in some themes, and the
     * current row need not be selected.
     */
    void PaintCurrentRowFrame();

    /// Refresh the reserved right margin from the currently
    /// attached rail's `sizeHint().width()` and reposition it to
    /// span the viewport height. No-op when no rail is attached.
    void UpdateOverviewRailGeometry();

    /// Resolve the rail's effective width for margin reservation,
    /// preferring `sizeHint` and falling back to `minimumSizeHint`
    /// / `width` so callers that ship a fixed-width rail (via
    /// `setFixedWidth`) still get a positive reservation.
    [[nodiscard]] static int ResolvedRailWidth(const QWidget *rail);

    /**
     * @brief Makes the rows as high as the font of the cells needs. Rows that are not compact are also at least as high
     * as the style wants them.
     */
    void UpdateRowHeight();

    /** @brief Runs a change of the sizes of the table, after which it shows the same rows as before. */
    void KeepingPlace(bool followsTail, const std::function<void()> &change);

    void OnVerticalScrollValueChanged(int value);

    /// Refresh `mAtTailEdge` when the scrollbar range changes
    /// (typically a row insert growing `maximum` without moving
    /// `value`). Without this, a user at the previous tail would
    /// silently drift below it and the pill counter would never
    /// arm. Flag-only: a range change is not a user scroll, so the
    /// `userScrolled*` signals must stay silent.
    void OnVerticalScrollRangeChanged(int min, int max);

    /// Reading-position preservation hooks (chat-app pattern). Around
    /// each structural change we snapshot the topmost visible row and
    /// restore its pixel offset afterwards, so the user's view stays
    /// stable while new rows arrive at the top in newest-first mode.
    /// No-ops when the user is at the tail edge or when the
    /// orientation is the default `TailEdge::Bottom`.
    void OnRowsAboutToBeInserted(const QModelIndex &parent, int first, int last);
    void OnRowsInserted(const QModelIndex &parent, int first, int last);
    void OnLayoutAboutToBeChanged();
    void OnLayoutChanged();

    [[nodiscard]] bool ComputeAtTailEdge(int value) const;

    void SaveAnchorIfShouldPreserve();
    void RestoreAnchorIfSaved();

    /// Re-place `mTailPill` against the tail-side viewport edge,
    /// centred horizontally. No-op when the pill is absent.
    void PositionTailPill();

    /// Zero the pending-new-rows counter and fade the pill out.
    /// Called on tail-edge landings, `setModel`, `modelReset`, and
    /// suppression engagement.
    void ResetPendingNewRows();

    TailEdge mTailEdge = TailEdge::Bottom;

    /// True while the scrollbar is at the configured tail edge; lets
    /// `OnVerticalScrollValueChanged` emit edge-triggered signals.
    bool mAtTailEdge = true;

    /// Set by user-input paths (wheel, key press, scrollbar action)
    /// and consumed by `OnVerticalScrollValueChanged`. Programmatic
    /// value changes (this flag still false) are silent.
    bool mNextValueChangeIsUser = false;

    /// Topmost visible row captured before a pending structural change.
    /// Qt updates the persistent index across the layout / insertion,
    /// so we can read its new pixel position on the way out.
    QPersistentModelIndex mPreservedAnchor;

    /// Pixel offset of the anchor row's top from the viewport top at
    /// save time. Typically <= 0.
    int mPreservedAnchorOffsetPx = 0;

    /// True iff `SaveAnchorIfShouldPreserve` captured an anchor; the
    /// matching `RestoreAnchorIfSaved` runs only then.
    bool mAnchorIsSaved = false;

    /// Connections to the currently-attached model; dropped on
    /// `setModel` before re-wiring.
    QList<QMetaObject::Connection> mModelConnections;

    /// Non-owning. Wired by `MainWindow`; null on standalone test
    /// fixtures. Anchor slots null-check before dereferencing.
    AnchorManager *mAnchors = nullptr;

    /**
     * @brief Decides whether the start page may be shown. Empty when only the row count matters.
     */
    std::function<bool()> mStartPageCondition;

    /// Floating "N new lines" pill parented to the viewport.
    /// `QPointer` so a viewport teardown zeroes the pointer before
    /// our destructor runs.
    QPointer<JumpToTailPill> mTailPill;

    /** @brief Paints the cells, except for those of a level column with icons. */
    LogCellDelegate *mCellDelegate = nullptr;

    /** @brief The font of the cells. Empty as long as they use the font of the table. */
    std::optional<QFont> mCellFont;
    bool mCompactRows = false;

    /** @brief How much larger than usual the rows are. */
    qreal mZoom = 1.0;

    ColumnWidthScaler mColumnWidths{this};

    /// Running count of *visible* (post-filter) rows that arrived
    /// while the user was scrolled away from the tail. Reset on
    /// any tail-edge landing, on model swap, or when suppression
    /// engages.
    int mPendingNewRows = 0;

    /// Mirror of `actionFollowTail`. While set, `OnRowsInserted`
    /// short-circuits even if `mAtTailEdge` momentarily drops to
    /// false between an insert's geometry pass and the follow-up
    /// scroll-back. Kept separate from `mAtTailEdge` because that
    /// flag also feeds the anchor / signal state machines.
    bool mPendingNewRowsSuppressed = false;

    /// Non-owning. `QPointer` so a rail widget destroyed by its
    /// original owner zeroes here before our next geometry pass.
    QPointer<QWidget> mOverviewRail;

    /// Reserved right-margin width in device-independent px (the
    /// rail's `sizeHint().width()`; zero when no rail is attached).
    /// Cached so `updateGeometries` doesn't re-query `sizeHint` on
    /// every model / column / header change.
    ///
    /// `QAbstractScrollArea` reserves `PM_ScrollBarExtent` for the
    /// vertical scrollbar independently of viewport margins, so
    /// this margin is *just* the rail width — the scrollbar sits
    /// past the rail.
    int mReservedRightMargin = 0;

    /// True while `updateGeometries()` is inside the rail-margin
    /// `setViewportMargins()` call. `viewportEvent()` reads this to
    /// swallow the viewport `Resize` event that would otherwise
    /// re-enter `updateGeometries` and wipe the margin.
    bool mApplyingRailMargin = false;
};
