/**
 * @brief Paints the histogram of rows over time and turns clicks and keys on it into requests.
 *
 * HistogramModel counts the rows and HistogramDock holds the widget and the model.
 */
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

/**
 * @brief Bars of the rows in each time span, stacked by level, with marks for anchors.
 *
 * A click on a bar emits bucketClicked and a drag over bars emits timeRangeSelected. With the keyboard, Left, Right,
 * Home and End choose a bar, Enter clicks it and the menu key opens the menu for it. The model and the theme are not
 * owned and must outlive the widget.
 */
class HistogramWidget : public QWidget
{
    Q_OBJECT

public:
    HistogramWidget(HistogramModel *model, const ThemeControl &theme, QWidget *parent = nullptr);

    /**
     * @brief The line below the bars: the time span and counts of the column under the mouse or chosen with the
     * keyboard, or else a summary of the plot. Empty without a time column.
     */
    [[nodiscard]] QString DetailsText() const;

    /** @brief Why there are no bars. Empty if there are some. */
    [[nodiscard]] QString EmptyText() const;

    /** @brief The area of the bars, in the coordinates of the widget. */
    [[nodiscard]] QRect PlotRect() const;

    /** @brief The area of the marks of anchors, which lies over the top of the bars. Empty if there are no anchors. */
    [[nodiscard]] QRect AnchorTickRect() const;

signals:
    /** @brief Emitted for a click on a bar, with the index of its bucket in the model. */
    void bucketClicked(std::size_t bucketIndex);

    /**
     * @brief Emitted in place of bucketClicked for a click on a mark, with the first anchored row of that column in
     * the model of the session.
     */
    void anchorClicked(int sourceRow);

    /**
     * @brief Emitted when the user has dragged over a range. The times are in microseconds since the epoch, and both
     * belong to the range.
     */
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

    /** @brief The column at a position, kept within the plot. No value without bars or without room for them. */
    [[nodiscard]] std::optional<std::size_t> VisualColumnAtX(int x) const;

    /** @brief The first bucket of a column with a shown row, or its first bucket if it has none. */
    [[nodiscard]] std::size_t FirstNonEmptyBucketInColumn(std::size_t columnIndex) const;

    /** @brief The buckets of a column, as a range whose end is not part of it. Empty for a column that does not exist.
     */
    [[nodiscard]] std::pair<std::size_t, std::size_t> BucketRangeForVisualColumn(std::size_t columnIndex) const;

    /** @brief Draws the marks of anchors over the columns of their rows. */
    void PaintAnchorTickStrip(QPainter &painter);

    /** @brief The area of the line below the bars. Empty if the widget is too low for it. */
    [[nodiscard]] QRect DetailsRect() const;

    /** @brief Follows the mouse, and repaints the line below the bars when it reaches another column. */
    void UpdateHoverState(const QPoint &pos);

    QPointer<HistogramModel> mModel;
    QPointer<const ThemeControl> mTheme;

    /** @brief Set once the mouse has moved far enough after a press. Without that, the release is a click. */
    bool mDragging = false;
    /** @brief Where the drag started. */
    int mDragStartX = -1;
    /** @brief Where the drag is now. */
    int mDragCurrentX = -1;
    /**
     * @brief The column under the mouse, or -1. It is a column and not a bucket, so that the text matches what was
     * painted.
     */
    int mLastHoverBucket = -1;

    /** @brief The start of the chosen bar. A time, because new rows and another bucket size move the columns. */
    std::optional<loglib::TimeStamp> mCurrentTime;

    static constexpr int DRAG_THRESHOLD_PIXELS = 3;
};

} // namespace logapp
