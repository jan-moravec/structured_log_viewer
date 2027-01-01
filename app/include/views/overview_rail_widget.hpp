/**
 * @brief The strip beside the log table that shows the whole log at a glance.
 *
 * OverviewRailModel divides the rows into one bucket for each row of pixels. LogSessionView owns the widget and the
 * model, and LogTableView keeps a margin for the widget and places it there.
 */
#pragma once

#include "settings/app_settings.hpp"

#include <QPointer>
#include <QRect>
#include <QSize>
#include <QString>
#include <QWidget>

#include <climits>
#include <cstddef>
#include <cstdint>

class QAbstractItemView;
class QContextMenuEvent;
class QMouseEvent;
class QPaintEvent;
class QHideEvent;
class QResizeEvent;
class QShowEvent;
class QTimer;
class QWheelEvent;

namespace logapp
{

class OverviewRailModel;
class ThemeControl;

/**
 * @brief Paints the levels, search matches and anchors of the whole log, and the part that the table shows.
 *
 * Each row of pixels stands for a part of the rows. Its bar is wider the more rows it has, and is split by their
 * levels. While a search is active, its matches have a lane at the right edge. An anchor marks the whole width. A click
 * or a drag asks to go to a row, and the wheel scrolls the table.
 */
class OverviewRailWidget : public QWidget
{
    Q_OBJECT

public:
    /**
     * @brief Creates the rail of a table.
     *
     * The model, the theme and the table view are not owned and must outlive the widget. The view only tells which rows
     * are visible.
     */
    OverviewRailWidget(
        OverviewRailModel *model, const ThemeControl &theme, QAbstractItemView *tableView, QWidget *parent = nullptr
    );

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

    /** @brief Makes the rail narrow, medium or wide. The table has to reserve its margin again. */
    void SetWidthMode(OverviewRailWidthMode mode);

    [[nodiscard]] OverviewRailWidthMode WidthMode() const noexcept
    {
        return mWidthMode;
    }

    /** @brief The box that marks the rows that the table shows. Empty without a table or rows. */
    [[nodiscard]] QRect ViewportIndicatorRect() const;

    /**
     * @brief The top of a bucket. The number of buckets gives the bottom of the last one. -1 without buckets or
     * height.
     */
    [[nodiscard]] int BucketTop(std::size_t bucket) const;

    /**
     * @brief The width of the bar of a bucket, on a logarithmic scale, so that the fullest bucket has the whole width.
     * A bucket with rows has a bar, and an empty one has none.
     */
    [[nodiscard]] static int BarWidth(std::uint32_t count, std::uint32_t maxCount, int columnWidth);

signals:
    /**
     * @brief Emitted for a click or a drag on the rail. A click asks to select the row too, and a drag only to scroll
     * there.
     */
    void proxyRowClicked(int proxyRow, bool replaceSelection);

    /** @brief The user does not want to see the rail any more. */
    void hideRequested();

protected:
    void contextMenuEvent(QContextMenuEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;

    /** @brief Fills the buckets, which a hidden rail has dropped. It does not wait for a change of the size. */
    void showEvent(QShowEvent *event) override;

    /** @brief Cancels a waiting update of the buckets, which would fill them again after the rail was turned off. */
    void hideEvent(QHideEvent *event) override;

private:
    /** @brief The part of the rail that stands for the rows, which leaves a small space at the top and bottom. */
    [[nodiscard]] QRect InteractiveRailRect() const;

    /** @brief Gives the model one bucket for each row of pixels. */
    void SyncBucketCountToHeight();

    /** @brief Emits proxyRowClicked for a position. A drag does not repeat the same row. */
    void EmitProxyRowForY(int y, bool replaceSelection);

    QPointer<OverviewRailModel> mModel;
    QPointer<const ThemeControl> mTheme;
    QPointer<QAbstractItemView> mTableView;

    /** @brief The row that a drag emitted last, or INT_MIN before the first one. */
    int mLastEmittedRow = INT_MIN;

    /** @brief Whether the left button is down on the rail. The wheel does nothing then. */
    bool mDragging = false;

    /** @brief The width that the preference asks for. */
    OverviewRailWidthMode mWidthMode = OverviewRailWidthMode::Medium;

    /** @brief The tops of the buckets, kept while the buckets and the height stay the same. */
    std::vector<int> mCachedYEdges;
    std::size_t mCachedYEdgesBuckets = 0;
    int mCachedYEdgesRailTop = INT_MIN;
    int mCachedYEdgesRailHeight = INT_MIN;

    /** @brief Waits for a drag of the window border to stop, because new buckets make a search read the log again. */
    QTimer *mBucketSyncTimer = nullptr;
};

} // namespace logapp
