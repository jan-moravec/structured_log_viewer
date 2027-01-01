#pragma once

#include "models/histogram_model.hpp"

#include <loglib/core/log_value.hpp>
#include <loglib/query/time_histogram.hpp>

#include <QPointer>
#include <QString>
#include <QWidget>

#include <cstddef>
#include <optional>

class QContextMenuEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QWheelEvent;

namespace logapp
{

class HistogramModel;
class ThemeControl;

/// Bar-chart strip that renders `HistogramModel::Bars()` and drives
/// two interactions:
///   - Single click on a bar -> `bucketClicked(bucketIndex)`.
///   - Horizontal click-drag -> `timeRangeSelected(fromUs, toUs)` on
///     release (epoch microseconds, inclusive).
///
/// With the keyboard, Left, Right, Home and End choose a bar, Enter clicks
/// it and the context menu acts on it.
///
/// Uses a plain `QWidget::paintEvent` (no chart framework) so live-tail
/// updates cost one `update()` per coalesced batch. Owns no data:
/// borrows `HistogramModel` and `ThemeControl`; both must outlive it.
class HistogramWidget : public QWidget
{
    Q_OBJECT

public:
    HistogramWidget(HistogramModel *model, const ThemeControl &theme, QWidget *parent = nullptr);

    /// Text of the details strip: the hovered column, or the one chosen
    /// with the keyboard, with its time range and level counts. A
    /// summary of the plot without such a column. Empty without a time axis.
    [[nodiscard]] QString DetailsText() const;

    /** @brief Why there are no bars. Empty if there are some. */
    [[nodiscard]] QString EmptyText() const;

    /// Widget-coord rect where bars are painted. Excludes the outer
    /// padding and the details strip along the bottom. The anchor
    /// tick strip is an overlay *inside* this rect, not reserved above.
    [[nodiscard]] QRect PlotRect() const;

    /// Widget-coord rect for the anchor tick strip. Overlays the top
    /// of `PlotRect`; empty when no bucket carries an anchor.
    [[nodiscard]] QRect AnchorTickRect() const;

signals:
    /// Bar clicked (no drag). `bucketIndex` is valid in
    /// `HistogramModel::Index().Buckets()` at the moment of the click.
    void bucketClicked(std::size_t bucketIndex);

    /// Tick-strip clicked on a column that carries an anchor.
    /// `sourceRow` is the earliest anchored source-model row in that
    /// column, so consumers can scroll directly to the anchor rather
    /// than the bucket's first row. Emitted instead of `bucketClicked`
    /// for tick-zone clicks.
    void anchorClicked(int sourceRow);

    /// User dragged a range and released. Epoch microseconds,
    /// inclusive, invariantly `from <= to`.
    void timeRangeSelected(qint64 fromEpochMicros, qint64 toEpochMicros);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    /** @brief Says how many rows are counted and how much time a bar covers. */
    [[nodiscard]] QString CountText() const;

    /** @brief Asks to show only the rows in a range of buckets. The end is not part of it. */
    void SelectTimeOf(std::size_t firstBucket, std::size_t endBucket);

    /** @brief The visual column of the bar that was chosen with the keyboard, or nothing if that bar is gone. */
    [[nodiscard]] std::optional<std::size_t> CurrentColumn() const;

    /** @brief Chooses a bar for Left, Right, Home or End. Returns false for other keys, or without bars. */
    bool MoveCurrentColumn(int key);

    void ZoomIn();
    void ZoomOut();
    void CancelDrag();

    /// Visual-column index for pixel @p x, clamped to the visible
    /// range. `nullopt` when the index is empty or the plot rect is
    /// degenerate. Single source of truth so click / hover / drag
    /// agree with the paint layout.
    [[nodiscard]] std::optional<std::size_t> VisualColumnAtX(int x) const;

    /// First raw bucket in the visual column @p columnIndex with a row
    /// that the filter shows. Falls back to the column's first bucket
    /// when there is none (caller then surfaces a "no visible row" hint).
    [[nodiscard]] std::size_t FirstNonEmptyBucketInColumn(std::size_t columnIndex) const;

    /// Half-open raw-bucket range `[begin, end)` merged into visual
    /// column @p columnIndex. Empty range when out of bounds.
    [[nodiscard]] std::pair<std::size_t, std::size_t> BucketRangeForVisualColumn(std::size_t columnIndex) const;

    /// Paint the anchor tick strip. Uses the same stride as the bar
    /// pass so ticks line up with the columns underneath. No-op when
    /// the model isn't wired or no anchor exists.
    void PaintAnchorTickStrip(QPainter &painter);

    /// Widget-coord rect for the always-visible details strip below
    /// the bars. Empty when the widget is too short to fit it.
    [[nodiscard]] QRect DetailsRect() const;

    /// Refresh hover state from pointer position @p pos. Updates
    /// `mLastHoverBucket` and requests a partial repaint of
    /// `DetailsRect` only when the visual column changes.
    void UpdateHoverState(const QPoint &pos);

    QPointer<HistogramModel> mModel;
    QPointer<const ThemeControl> mTheme;

    /// True once the mouse has moved past the drag threshold. Between
    /// press and release-without-drag, the widget reports a click.
    bool mDragging = false;
    /// Anchor pixel of the current drag.
    int mDragStartX = -1;
    /// Latest pixel of the current drag (updated in `mouseMoveEvent`).
    int mDragCurrentX = -1;
    /// Last visual-column index the pointer was over. `-1` when
    /// outside the plot rect or invalidated by a data / theme change.
    /// Stored as a visual-column index (not raw bucket) so the details
    /// text matches exactly what paint drew.
    int mLastHoverBucket = -1;

    /** @brief The start of the chosen bar. A time, because new rows and another bucket size move the columns. */
    std::optional<loglib::TimeStamp> mCurrentTime;

    static constexpr int DRAG_THRESHOLD_PIXELS = 3;
};

} // namespace logapp
