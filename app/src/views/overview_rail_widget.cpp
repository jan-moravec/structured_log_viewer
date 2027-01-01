#include "views/overview_rail_widget.hpp"

#include "models/overview_rail_model.hpp"
#include "theme/color_math.hpp"
#include "theme/theme_control.hpp"
#include "views/log_table_view.hpp"

#include <loglib/core/log_level.hpp>
#include <loglib/support/theme.hpp>

#include <QAbstractItemView>
#include <QAbstractProxyModel>
#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QContextMenuEvent>
#include <QEvent>
#include <QFontMetrics>
#include <QHideEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPointF>
#include <QPointingDevice>
#include <QRect>
#include <QResizeEvent>
#include <QScrollBar>
#include <QShowEvent>
#include <QSize>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTimer>
#include <QWheelEvent>
#include <QWidget>
#include <Qt>

#include <algorithm>
#include <array>
#include <bitset>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace logapp
{

namespace
{

/** The space at the top and bottom, so that the marks are not cut off. */
constexpr int RAIL_VERTICAL_INSET = 2;

/** The space at the left and right of the bars. */
constexpr int RAIL_UNDERLAY_INSET = 1;

/** The lane of the search matches takes this part of the width, but it never gets narrower than this. */
constexpr int MATCH_LANE_DIVISOR = 4;
constexpr int MIN_MATCH_LANE_PX = 3;
constexpr int MATCH_LANE_GAP_PX = 1;

/** The least width of a bar, so that one row can be seen. */
constexpr int MIN_BAR_WIDTH_PX = 2;

/** The least width of the part of a level, so that a rare one does not round to nothing. */
constexpr int MIN_SEGMENT_WIDTH_PX = 1;

/**
 * The least size of the part of a bar that shows errors, so that one error among many thousands of rows can be seen.
 * The width is a part of the bar. The histogram draws errors at least as high too.
 */
constexpr int MIN_ERROR_WIDTH_DIVISOR = 4;
constexpr int MIN_ERROR_HEIGHT_PX = 2;

/** The alpha of the line at the left edge. */
constexpr int SEPARATOR_ALPHA = 255;

/** The alpha of the fill of the box of visible rows, through which the bars show. */
constexpr int INDICATOR_FILL_ALPHA = 60;

/** The alpha of the outline of that box. */
constexpr int INDICATOR_OUTLINE_ALPHA = 200;

/** The corner radius of that box. */
constexpr int INDICATOR_CORNER_RADIUS = 3;

/** The least height of that box, so that it can be seen and hit in a long log. */
constexpr int INDICATOR_MIN_HEIGHT_PX = 12;

/** The least width of the rail, which the mouse can still hit with a small font. */
constexpr int RAIL_MIN_WIDTH_PX = 24;

/** The largest width of the rail. */
constexpr int RAIL_MAX_WIDTH_PX = 128;

/** How much wider each setting of the width is than the base. */
constexpr double RAIL_WIDTH_SCALE_NARROW = 1.0;
constexpr double RAIL_WIDTH_SCALE_MEDIUM = 1.5;
constexpr double RAIL_WIDTH_SCALE_WIDE = 2.0;

/** Added to the base width, so that the rail does not look like a part of the scroll bar. */
constexpr int RAIL_WIDTH_PADDING = 2;

/** How long to wait after a change of the height before the buckets are made again. */
constexpr int BUCKET_SYNC_DEBOUNCE_MS = 100;

QColor ColorForAnchorSlot(const ThemeControl &theme, std::uint8_t colorIndex, const QPalette &palette)
{
    // Anchors have the row colors of the theme.
    const QBrush brush = theme.Style().AnchorBrushFor(colorIndex, static_cast<int>(Qt::BackgroundRole));
    if (brush.style() != Qt::NoBrush)
    {
        return brush.color();
    }
    return palette.color(QPalette::Highlight);
}

/**
 * How full a bucket is, from 0 to 1, on a logarithmic scale, so that a bucket with few rows stays visible beside one
 * with many.
 */
[[nodiscard]] double IntensityForCount(std::uint32_t count, std::uint32_t maxCount) noexcept
{
    if (count == 0 || maxCount == 0)
    {
        return 0.0;
    }
    const double num = std::log2(static_cast<double>(count) + 1.0);
    const double den = std::log2(static_cast<double>(maxCount) + 1.0);
    if (den <= 0.0)
    {
        return 0.0;
    }
    return std::clamp(num / den, 0.0, 1.0);
}

[[nodiscard]] double WidthScaleForMode(OverviewRailWidthMode mode) noexcept
{
    switch (mode)
    {
    case OverviewRailWidthMode::Narrow:
        return RAIL_WIDTH_SCALE_NARROW;
    case OverviewRailWidthMode::Wide:
        return RAIL_WIDTH_SCALE_WIDE;
    case OverviewRailWidthMode::Medium:
    default:
        return RAIL_WIDTH_SCALE_MEDIUM;
    }
}

/** The levels in the order of their severity, which is the order of the parts of a bar from the left. */
constexpr std::array<loglib::LogLevel, loglib::CANONICAL_LEVEL_COUNT + 1> SEVERITY_DESCENDING{
    loglib::LogLevel::Fatal,
    loglib::LogLevel::Error,
    loglib::LogLevel::Warn,
    loglib::LogLevel::Info,
    loglib::LogLevel::Debug,
    loglib::LogLevel::Trace,
    loglib::LogLevel::Unknown,
};

/** Fatal and Error come first, so their parts are the left end of a bar. */
constexpr std::size_t ERROR_LEVEL_COUNT = 2;

/** The width of the part of a bar for each level, in the order of SEVERITY_DESCENDING. */
using SegmentWidths = std::array<int, SEVERITY_DESCENDING.size()>;

/**
 * Splits a bar into the parts of its levels. Each level with rows gets a least width first, and the rest is shared by
 * the logarithms of the counts, so a rare level stays visible beside a frequent one. The errors get at least a part of
 * the bar.
 */
SegmentWidths SplitBar(const loglib::LevelBucket &levels, int barWidth)
{
    SegmentWidths widths{};
    std::array<double, SEVERITY_DESCENDING.size()> weights{};
    double totalWeight = 0.0;
    int reserved = 0;
    for (std::size_t s = 0; s < SEVERITY_DESCENDING.size(); ++s)
    {
        const std::uint32_t count = levels.counts[static_cast<std::size_t>(SEVERITY_DESCENDING[s])];
        if (count > 0)
        {
            widths[s] = MIN_SEGMENT_WIDTH_PX;
            reserved += MIN_SEGMENT_WIDTH_PX;
            weights[s] = std::log2(static_cast<double>(count) + 1.0);
            totalWeight += weights[s];
        }
    }

    const int extra = std::max(0, barWidth - reserved);
    if (extra > 0 && totalWeight > 0.0)
    {
        int allocated = 0;
        for (std::size_t s = 0; s < SEVERITY_DESCENDING.size(); ++s)
        {
            if (weights[s] > 0.0)
            {
                widths[s] += static_cast<int>((weights[s] / totalWeight) * static_cast<double>(extra));
            }
            allocated += widths[s];
        }
        // What rounding leaves over goes to the level with the most rows, so that the bar ends at its width.
        if (allocated < barWidth)
        {
            const auto heaviest = std::distance(weights.begin(), std::max_element(weights.begin(), weights.end()));
            widths[static_cast<std::size_t>(heaviest)] += barWidth - allocated;
        }
    }

    const int errorWidth = widths[0] + widths[1];
    const int missing = (barWidth / MIN_ERROR_WIDTH_DIVISOR) - errorWidth;
    if (errorWidth > 0 && missing > 0)
    {
        // The widest other part has enough room, because the errors have less than their share.
        int &widest = *std::max_element(widths.begin() + ERROR_LEVEL_COUNT, widths.end());
        const int moved = std::clamp(widest - MIN_SEGMENT_WIDTH_PX, 0, missing);
        widest -= moved;
        widths[weights[1] > weights[0] ? 1 : 0] += moved;
    }
    return widths;
}

/** What the passes of the rail draw with. */
struct RailPaint
{
    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    QPainter &painter;
    const QPalette &palette;
    const ThemeControl &theme;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)

    std::span<const OverviewRailModel::Bucket> buckets;

    // The top of each bucket, followed by the bottom of the last one.
    std::span<const int> yEdges;

    // The column of the bars and marks.
    int left = 0;
    int width = 0;

    /** The rectangle of this width at this place in the row of a bucket. */
    [[nodiscard]] QRect RectOf(std::size_t bucket, int x, int rectWidth) const
    {
        return {x, yEdges[bucket], rectWidth, std::max(1, yEdges[bucket + 1] - yEdges[bucket])};
    }
};

/**
 * Draws one bar for each bucket with rows. Its width says how many rows the bucket has, on a logarithmic scale, and its
 * parts say how many of them each level has.
 */
void PaintBars(const RailPaint &rail, int barsWidth)
{
    std::uint32_t maxCount = 0;
    for (const auto &bucket : rail.buckets)
    {
        maxCount = std::max(maxCount, bucket.levels.Total());
    }

    const auto hasErrors = [&rail](std::size_t i) {
        const auto &counts = rail.buckets[i].levels.counts;
        return counts[static_cast<std::size_t>(loglib::LogLevel::Fatal)] > 0 ||
               counts[static_cast<std::size_t>(loglib::LogLevel::Error)] > 0;
    };
    // The lower ends of errors that need more height than their bucket has. They cover a part of the next bucket.
    std::vector<std::pair<QRect, QColor>> errorEnds;
    for (std::size_t i = 0; i < rail.buckets.size(); ++i)
    {
        const std::uint32_t count = rail.buckets[i].levels.Total();
        if (count == 0)
        {
            continue;
        }
        const int barWidth = OverviewRailWidget::BarWidth(count, maxCount, barsWidth);
        const SegmentWidths widths = SplitBar(rail.buckets[i].levels, barWidth);
        int x = rail.left;
        for (std::size_t s = 0; s < SEVERITY_DESCENDING.size(); ++s)
        {
            if (widths[s] == 0)
            {
                continue;
            }
            const int width = std::min(widths[s], barWidth - (x - rail.left));
            if (width <= 0)
            {
                break;
            }
            const QColor color = rail.theme.Style().ChartColorFor(SEVERITY_DESCENDING[s]);
            const QRect part = rail.RectOf(i, x, width);
            rail.painter.fillRect(part, color);
            if (s < ERROR_LEVEL_COUNT && part.height() < MIN_ERROR_HEIGHT_PX && i + 1 < rail.buckets.size() &&
                !hasErrors(i + 1))
            {
                errorEnds.emplace_back(
                    QRect(x, part.y() + part.height(), width, MIN_ERROR_HEIGHT_PX - part.height()), color
                );
            }
            x += width;
        }
    }
    for (const auto &[end, color] : errorEnds)
    {
        rail.painter.fillRect(end, color);
    }
}

/** Marks the buckets with matches of a search, in a lane at the right edge of the column. */
void PaintMatches(const RailPaint &rail, int laneWidth)
{
    const QColor base = rail.palette.color(QPalette::Base);
    const QColor color = WithContrast(MatchColorsFor(base).background, base, SHAPE_CONTRAST);
    const int laneLeft = rail.left + rail.width - laneWidth;
    for (std::size_t i = 0; i < rail.buckets.size(); ++i)
    {
        if (rail.buckets[i].matchCount != 0)
        {
            rail.painter.fillRect(rail.RectOf(i, laneLeft, laneWidth), color);
        }
    }
}

/** Marks the buckets with anchors over the whole column. A bucket with several colors shows the first one. */
void PaintAnchors(const RailPaint &rail)
{
    for (std::size_t i = 0; i < rail.buckets.size(); ++i)
    {
        const auto &mask = rail.buckets[i].anchorSlots;
        if (mask.none())
        {
            continue;
        }
        std::size_t slot = 0;
        while (!mask.test(slot))
        {
            ++slot;
        }
        const QColor color = ColorForAnchorSlot(rail.theme, static_cast<std::uint8_t>(slot), rail.palette);
        rail.painter.fillRect(rail.RectOf(i, rail.left, rail.width), color);
    }
}

/** Draws the rows that the table shows as a rounded, translucent box with an outline. */
void PaintVisibleArea(const RailPaint &rail, const QRect &area)
{
    if (area.isEmpty())
    {
        return;
    }
    QColor fill = rail.palette.color(QPalette::Highlight);
    fill.setAlpha(INDICATOR_FILL_ALPHA);
    QColor outline = rail.palette.color(QPalette::Highlight);
    outline.setAlpha(INDICATOR_OUTLINE_ALPHA);
    QPen pen(outline);
    pen.setCosmetic(true);
    pen.setWidth(1);

    rail.painter.save();
    rail.painter.setBrush(fill);
    rail.painter.setPen(pen);
    // Half a pixel inside, so that the thin pen covers whole pixels.
    const QRectF rounded(area.left() + 0.5, area.top() + 0.5, area.width() - 1.0, area.height() - 1.0);
    rail.painter.drawRoundedRect(rounded, INDICATOR_CORNER_RADIUS, INDICATOR_CORNER_RADIUS);
    rail.painter.restore();
}

} // namespace

OverviewRailWidget::OverviewRailWidget(
    OverviewRailModel *model, const ThemeControl &theme, QAbstractItemView *tableView, QWidget *parent
)
    : QWidget(parent), mModel(model), mTheme(&theme), mTableView(tableView)
{
    // The chart colors are made for the base color, which paintEvent fills itself.
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(false);
    setCursor(Qt::ArrowCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    setAutoFillBackground(true);
    setBackgroundRole(QPalette::Base);

    if (mModel != nullptr)
    {
        connect(mModel, &OverviewRailModel::bucketsChanged, this, qOverload<>(&QWidget::update));
        connect(mModel, &OverviewRailModel::matchesChanged, this, qOverload<>(&QWidget::update));
        connect(mModel, &OverviewRailModel::anchorBucketsChanged, this, qOverload<>(&QWidget::update));
    }

    if (mTableView != nullptr)
    {
        if (auto *vbar = mTableView->verticalScrollBar(); vbar != nullptr)
        {
            connect(vbar, &QAbstractSlider::valueChanged, this, qOverload<>(&QWidget::update));
            connect(vbar, &QAbstractSlider::rangeChanged, this, [this](int, int) { update(); });
        }
    }

    // See BUCKET_SYNC_DEBOUNCE_MS.
    mBucketSyncTimer = new QTimer(this);
    mBucketSyncTimer->setObjectName(QStringLiteral("overviewRailBucketSyncTimer"));
    mBucketSyncTimer->setSingleShot(true);
    mBucketSyncTimer->setInterval(BUCKET_SYNC_DEBOUNCE_MS);
    connect(mBucketSyncTimer, &QTimer::timeout, this, &OverviewRailWidget::SyncBucketCountToHeight);
}

void OverviewRailWidget::SetWidthMode(OverviewRailWidthMode mode)
{
    if (mWidthMode == mode)
    {
        return;
    }
    mWidthMode = mode;
    // The table reads the new size and reserves its margin again.
    updateGeometry();
    update();
}

QSize OverviewRailWidget::sizeHint() const
{
    // Twice the larger of the scroll bar and a letter, scaled by the width setting and kept within limits.
    const QStyle *s = style();
    const int scrollbarExtent = (s != nullptr) ? s->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, this) : 0;
    const int fontExtent = fontMetrics().horizontalAdvance(QLatin1Char('M'));
    const int base = std::max({2 * scrollbarExtent, 2 * fontExtent, RAIL_MIN_WIDTH_PX}) + RAIL_WIDTH_PADDING;
    const double scaled = static_cast<double>(base) * WidthScaleForMode(mWidthMode);
    const int extent = std::clamp(static_cast<int>(std::lround(scaled)), RAIL_MIN_WIDTH_PX, RAIL_MAX_WIDTH_PX);
    return {extent, 0};
}

QSize OverviewRailWidget::minimumSizeHint() const
{
    return {RAIL_MIN_WIDTH_PX, 0};
}

int OverviewRailWidget::BucketTop(std::size_t bucket) const
{
    const QRect rail = InteractiveRailRect();
    if (mModel == nullptr || mModel->BucketCount() == 0 || rail.isEmpty())
    {
        return -1;
    }
    const std::size_t nBuckets = mModel->BucketCount();
    const std::size_t clamped = std::min(bucket, nBuckets);
    return rail.top() + static_cast<int>((clamped * static_cast<std::size_t>(rail.height())) / nBuckets);
}

int OverviewRailWidget::BarWidth(std::uint32_t count, std::uint32_t maxCount, int columnWidth)
{
    if (columnWidth <= 0 || count == 0 || maxCount == 0)
    {
        return 0;
    }
    const double intensity = IntensityForCount(count, maxCount);
    const int barWidth = static_cast<int>(std::round(intensity * static_cast<double>(columnWidth)));
    return std::clamp(barWidth, MIN_BAR_WIDTH_PX, columnWidth);
}

void OverviewRailWidget::paintEvent(QPaintEvent * /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QPalette pal = palette();
    const QRect widgetRect = rect();

    // The widget fills its background itself, see the constructor.
    painter.fillRect(widgetRect, pal.color(QPalette::Base));

    // A line at the left edge, so that the rail ends clearly at the rows with every palette.
    if (widgetRect.width() > 0)
    {
        QColor sepColor = pal.color(QPalette::Dark);
        sepColor.setAlpha(SEPARATOR_ALPHA);
        painter.fillRect(QRect(widgetRect.left(), widgetRect.top(), 1, widgetRect.height()), sepColor);
    }

    if (mModel == nullptr || mModel->BucketCount() == 0)
    {
        return;
    }

    const QRect rail = InteractiveRailRect();
    if (rail.isEmpty())
    {
        return;
    }

    const auto buckets = mModel->Buckets();
    const std::size_t nBuckets = buckets.size();
    const int railTop = rail.top();
    const int railHeight = rail.height();
    if (railHeight <= 0 || nBuckets == 0)
    {
        return;
    }

    // The edges of the buckets are the same for every pass, so the seams match. They are kept for the next paint,
    // because dragging the scroll bar paints often.
    if (mCachedYEdgesBuckets != nBuckets || mCachedYEdgesRailTop != railTop || mCachedYEdgesRailHeight != railHeight)
    {
        mCachedYEdges.assign(nBuckets + 1, 0);
        for (std::size_t i = 0; i <= nBuckets; ++i)
        {
            mCachedYEdges[i] = BucketTop(i);
        }
        mCachedYEdgesBuckets = nBuckets;
        mCachedYEdgesRailTop = railTop;
        mCachedYEdgesRailHeight = railHeight;
    }

    const RailPaint paint{
        .painter = painter,
        .palette = pal,
        .theme = *mTheme,
        .buckets = buckets,
        .yEdges = mCachedYEdges,
        .left = rail.left() + RAIL_UNDERLAY_INSET,
        .width = std::max(1, rail.width() - (2 * RAIL_UNDERLAY_INSET)),
    };
    // The matches of a search have a lane of their own at the right edge, so the levels stay visible beside them.
    const bool searching = mModel->HasMatchTicks();
    const int laneWidth = std::min(paint.width, std::max(MIN_MATCH_LANE_PX, paint.width / MATCH_LANE_DIVISOR));

    // Anchors come after matches, so a mark that the user set wins over the state of a search.
    PaintBars(paint, searching ? std::max(1, paint.width - laneWidth - MATCH_LANE_GAP_PX) : paint.width);
    if (searching)
    {
        PaintMatches(paint, laneWidth);
    }
    if (mModel->HasAnchorTicks())
    {
        PaintAnchors(paint);
    }
    PaintVisibleArea(paint, ViewportIndicatorRect());
}

void OverviewRailWidget::contextMenuEvent(QContextMenuEvent *event)
{
    auto *const menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(tr("Hide Overview Rail"), this, &OverviewRailWidget::hideRequested);
    menu->popup(event->globalPos());
    event->accept();
}

void OverviewRailWidget::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
    {
        QWidget::mousePressEvent(event);
        return;
    }
    mDragging = true;
    mLastEmittedRow = INT_MIN;
    // A click selects the row, as a click on a mark of the histogram does.
    EmitProxyRowForY(static_cast<int>(event->position().y()), /*replaceSelection=*/true);
    event->accept();
}

void OverviewRailWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (!mDragging)
    {
        QWidget::mouseMoveEvent(event);
        return;
    }
    // A drag only scrolls, so that the selected rows stay selected.
    EmitProxyRowForY(static_cast<int>(event->position().y()), /*replaceSelection=*/false);
    event->accept();
}

void OverviewRailWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
    {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    mDragging = false;
    mLastEmittedRow = INT_MIN;
    event->accept();
}

void OverviewRailWidget::wheelEvent(QWheelEvent *event)
{
    // The wheel scrolls the table, but not during a drag, which it would fight.
    if (mDragging)
    {
        event->accept();
        return;
    }
    if (mTableView == nullptr)
    {
        event->ignore();
        return;
    }
    auto *vbar = mTableView->verticalScrollBar();
    if (vbar == nullptr)
    {
        event->ignore();
        return;
    }
    // As a scroll of the scroll bar, with the position in its coordinates. It counts as a scroll by the user, which the
    // event does not say when it is sent this way.
    auto *logView = qobject_cast<LogTableView *>(mTableView.data());
    if (logView != nullptr)
    {
        logView->AttributeNextScrollToUser();
    }
    // A scroll bar that is at its end does not change.
    const int valueBefore = vbar->value();
    const QPointF globalPos = event->globalPosition();
    const QPointF localPos = vbar->mapFromGlobal(globalPos.toPoint());
    QWheelEvent translated(
        localPos,
        globalPos,
        event->pixelDelta(),
        event->angleDelta(),
        event->buttons(),
        event->modifiers(),
        event->phase(),
        event->inverted(),
        event->source(),
        event->pointingDevice()
    );
    QApplication::sendEvent(vbar, &translated);
    // No change followed, so the next change is not one by the user.
    if (logView != nullptr && vbar->value() == valueBefore)
    {
        logView->ClearNextScrollUserAttribution();
    }
    event->accept();
}

void OverviewRailWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // A drag of the window border changes the height often, and each new set of buckets makes a search read the log
    // again.
    if (mBucketSyncTimer != nullptr)
    {
        mBucketSyncTimer->start();
    }
    else
    {
        SyncBucketCountToHeight();
    }
}

void OverviewRailWidget::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    // A hidden rail drops its buckets, which a waiting update would fill again.
    if (mBucketSyncTimer != nullptr)
    {
        mBucketSyncTimer->stop();
    }
}

void OverviewRailWidget::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    // Fill the buckets at once. Without a size yet, resizeEvent does it.
    if (height() > 0)
    {
        if (mBucketSyncTimer != nullptr)
        {
            mBucketSyncTimer->stop();
        }
        SyncBucketCountToHeight();
    }
}

void OverviewRailWidget::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    // Style, palette and font changes shift the DPI-fluent width and the wash color. Force a fresh sizeHint, so that
    // the host view reserves the right margin again. ScreenChangeInternal stands for a change of the device pixel
    // ratio.
    switch (event->type())
    {
    case QEvent::StyleChange:
    case QEvent::PaletteChange:
    case QEvent::FontChange:
    case QEvent::ApplicationFontChange:
    case QEvent::ScreenChangeInternal:
        updateGeometry();
        update();
        break;
    default:
        break;
    }
}

QRect OverviewRailWidget::InteractiveRailRect() const
{
    // The rail stands for the whole log, from the first row at the top to the last at the bottom.
    QRect r = rect();
    r.adjust(0, RAIL_VERTICAL_INSET, 0, -RAIL_VERTICAL_INSET);
    return r;
}

QRect OverviewRailWidget::ViewportIndicatorRect() const
{
    if (mTableView == nullptr || mModel == nullptr)
    {
        return {};
    }
    // indexAt gives no row for a table without a model.
    if (mTableView->model() == nullptr)
    {
        return {};
    }
    // The count of the table is newer than that of the model, which can lag behind a stream.
    int totalRows = mTableView->model()->rowCount();
    if (totalRows <= 0)
    {
        totalRows = mModel->ProxyRowCount();
    }
    if (totalRows <= 0)
    {
        return {};
    }
    const QRect rail = InteractiveRailRect();
    if (rail.isEmpty())
    {
        return {};
    }
    const QRect viewport = mTableView->viewport()->rect();
    const int topRow = mTableView->indexAt(QPoint(0, 0)).row();
    // Below the last row, indexAt gives no row.
    const int bottomIdxRow = mTableView->indexAt(QPoint(0, std::max(0, viewport.height() - 1))).row();
    int bottomRow = (bottomIdxRow >= 0) ? bottomIdxRow : (totalRows - 1);

    int visibleTop = (topRow >= 0) ? topRow : 0;
    bottomRow = std::max(bottomRow, visibleTop);
    // Kept within the rows, which can differ for a moment.
    visibleTop = std::clamp(visibleTop, 0, totalRows - 1);
    bottomRow = std::clamp(bottomRow, visibleTop, totalRows - 1);

    const int railHeight = rail.height();
    const long long yTop =
        (static_cast<long long>(visibleTop) * static_cast<long long>(railHeight)) / static_cast<long long>(totalRows);
    const long long yBottom = (static_cast<long long>(bottomRow + 1) * static_cast<long long>(railHeight)) /
                              static_cast<long long>(totalRows);
    const int naturalHeight = static_cast<int>(yBottom - yTop);
    const int indicatorHeight = std::max(naturalHeight, INDICATOR_MIN_HEIGHT_PX);
    // A box that would be too low is made higher around its middle.
    const long long yCenter = (yTop + yBottom) / 2;
    int indicatorTop = rail.top() + static_cast<int>(yCenter) - (indicatorHeight / 2);
    // Kept within the rail.
    if (indicatorTop + indicatorHeight > rail.bottom() + 1)
    {
        indicatorTop = rail.bottom() + 1 - indicatorHeight;
    }
    indicatorTop = std::max(indicatorTop, rail.top());

    return {rail.left(), indicatorTop, rail.width(), indicatorHeight};
}

void OverviewRailWidget::SyncBucketCountToHeight()
{
    if (mModel == nullptr)
    {
        return;
    }
    const QRect rail = InteractiveRailRect();
    const int height = std::max(0, rail.height());
    // One bucket for each row of pixels. Nothing happens if the number stays the same.
    mModel->SetBucketCount(static_cast<std::size_t>(height));
}

void OverviewRailWidget::EmitProxyRowForY(int y, bool replaceSelection)
{
    if (mModel == nullptr)
    {
        return;
    }
    const QRect rail = InteractiveRailRect();
    if (rail.isEmpty())
    {
        return;
    }
    const int relativeY = y - rail.top();
    const int proxyRow = mModel->ProxyRowForYPixel(relativeY, rail.height());
    if (proxyRow < 0 || proxyRow == mLastEmittedRow)
    {
        return;
    }
    mLastEmittedRow = proxyRow;
    emit proxyRowClicked(proxyRow, replaceSelection);
}

} // namespace logapp
