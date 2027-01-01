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

/// Vertical inset so tick outlines don't clip against the widget's
/// top / bottom edges.
constexpr int RAIL_VERTICAL_INSET = 2;

/// Horizontal inset for the level-underlay column. Steps in 1 px
/// from the wash so the two read as concentric bands.
constexpr int RAIL_UNDERLAY_INSET = 1;

/// The lane of the search matches takes this part of the width, but it
/// never gets narrower than this.
constexpr int MATCH_LANE_DIVISOR = 4;
constexpr int MIN_MATCH_LANE_PX = 3;
constexpr int MATCH_LANE_GAP_PX = 1;

/// Minimum bar width for a non-empty bucket; guarantees a single
/// row still paints as a visible tick.
constexpr int MIN_BAR_WIDTH_PX = 2;

/// Minimum width per severity segment. Keeps a rare level from
/// rounding to zero; 1 px so the floor doesn't manufacture a
/// bright band on the left edge.
constexpr int MIN_SEGMENT_WIDTH_PX = 1;

/**
 * The least size of the part of a bar that shows errors, so that one error among many thousands of rows can be seen.
 * The width is a part of the bar. The histogram draws errors at least as high too.
 */
constexpr int MIN_ERROR_WIDTH_DIVISOR = 4;
constexpr int MIN_ERROR_HEIGHT_PX = 2;

/// Alpha for the 1 px separator at the rail's left edge.
constexpr int SEPARATOR_ALPHA = 255;

/// Viewport-indicator fill alpha; overlay marker without erasing
/// the underlying wash.
constexpr int INDICATOR_FILL_ALPHA = 60;

/// Viewport-indicator outline alpha (`QPalette::Highlight`).
constexpr int INDICATOR_OUTLINE_ALPHA = 200;

/// Corner radius on the viewport indicator; matches the platform's
/// rounded-thumb look.
constexpr int INDICATOR_CORNER_RADIUS = 3;

/// Minimum indicator height so a tall session still has a hittable
/// target.
constexpr int INDICATOR_MIN_HEIGHT_PX = 12;

/// Minimum rail width in DP; hittable at small font sizes.
constexpr int RAIL_MIN_WIDTH_PX = 24;

/// Maximum rail width post-scaling. Sized for `Wide × 2` on
/// accessibility themes with a large `PM_ScrollBarExtent`.
constexpr int RAIL_MAX_WIDTH_PX = 128;

/// Scale factors per `OverviewRailWidthMode`.
constexpr double RAIL_WIDTH_SCALE_NARROW = 1.0;
constexpr double RAIL_WIDTH_SCALE_MEDIUM = 1.5;
constexpr double RAIL_WIDTH_SCALE_WIDE = 2.0;

/// Extra pixels on the DPI-fluent base so the rail doesn't visually
/// merge with the scrollbar.
constexpr int RAIL_WIDTH_PADDING = 2;

/// Trailing-edge debounce for `SyncBucketCountToHeight()` on
/// resize. Each `SetBucketCount(H)` reallocates buckets and,
/// with Find open, forces a full rescan; a per-pixel drag storm
/// would freeze the UI without coalescing. `showEvent` bypasses
/// the timer.
constexpr int BUCKET_SYNC_DEBOUNCE_MS = 100;

QColor ColorForAnchorSlot(const ThemeControl &theme, std::uint8_t colorIndex, const QPalette &palette)
{
    // Anchor colours come from `theme.anchorPalette`. Passing
    // `Qt::BackgroundRole` returns the slot fill; the wrong role
    // yields an invalid brush and collapses to `Highlight`.
    const QBrush brush = theme.Style().AnchorBrushFor(colorIndex, static_cast<int>(Qt::BackgroundRole));
    if (brush.style() != Qt::NoBrush)
    {
        return brush.color();
    }
    return palette.color(QPalette::Highlight);
}

/// Log-scaled intensity in `[0, 1]` for a bucket with @p count
/// against rail-wide max @p maxCount. `log2(count + 1) /
/// log2(maxCount + 1)` keeps small bins visible next to hot
/// spots on power-law distributions (10 vs 10k reads ~30 %
/// instead of the linear 0.1 %). Returns 0 for an empty bucket.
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
        // Rounding leftovers go to the heaviest level, so the bar ends exactly at its width.
        if (allocated < barWidth)
        {
            const auto *const heaviest = std::max_element(weights.begin(), weights.end());
            widths[static_cast<std::size_t>(heaviest - weights.begin())] += barWidth - allocated;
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
    QPainter &painter;
    const QPalette &palette;
    const ThemeControl &theme;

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
    // Half a pixel inside, so the cosmetic pen lands on whole rows and the corners are smooth.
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
    // Opaque `QPalette::Base` — same role the viewport and
    // histogram paint on. The chart colors are made for this
    // background. `WA_OpaquePaintEvent` skips Qt's auto-fill;
    // `paintEvent` does its own fill to avoid scroll-drag
    // artefacts.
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

    // Debounce for drag-resize storms; see `BUCKET_SYNC_DEBOUNCE_MS`.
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
    // Nudges the layout system so `LogTableView` re-reads
    // `sizeHint()` and refreshes the reserved right margin.
    updateGeometry();
    update();
}

QSize OverviewRailWidget::sizeHint() const
{
    // Base = `2 × max(PM_ScrollBarExtent, font 'M') + padding`,
    // floored at `RAIL_MIN_WIDTH_PX`. Width mode scales it, then
    // clamp into `[RAIL_MIN_WIDTH_PX, RAIL_MAX_WIDTH_PX]`.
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

    // Explicit background fill: `WA_OpaquePaintEvent` disables
    // Qt's auto-fill; without this the previous paint smears
    // during scrollbar drags.
    painter.fillRect(widgetRect, pal.color(QPalette::Base));

    // 1 px `Dark` separator at the left edge so the boundary
    // against the viewport reads on any palette. Painted (not
    // stylesheet) so it survives style overrides.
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
    // Fresh click commits: allow the handler to replace the
    // current selection with just this row (same idiom as the
    // histogram tick strip and anchors dock).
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
    // Scrubbing: scroll without touching the selection so a
    // carefully-built multi-row selection survives a rail scrub.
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
    // Swallow wheel during a drag so a fumbled scroll doesn't
    // fight the scrub. Otherwise forward to the table's
    // scrollbar so the rail behaves like an extension of it.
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
    // Translate local position into the scrollbar's coord space
    // before forwarding. `QAbstractSlider::wheelEvent` only reads
    // `angleDelta` today, but a future style / accessibility
    // layer inspecting the point would see coords outside `vbar`
    // without this. Global position stays as-is.
    //
    // Attribute the forthcoming `valueChanged` as user-driven:
    // `sendEvent` bypasses `LogTableView::wheelEvent` (the
    // normal attribution path), so we set the flag explicitly to
    // keep Follow-newest disengage correct even if a style /
    // platform path bypasses `triggerAction`.
    auto *logView = qobject_cast<LogTableView *>(mTableView.data());
    if (logView != nullptr)
    {
        logView->AttributeNextScrollToUser();
    }
    // Snapshot so we can detect the pinned-edge case: wheel
    // forwarded but scrollbar already at `minimum()` /
    // `maximum()`, so `valueChanged` never fires and the
    // attribution flag would survive until the next value change.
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
    // Pinned-edge cleanup: value didn't move, so
    // `OnVerticalScrollValueChanged` never fired and the flag we
    // set is stranded. Clear it so a later programmatic
    // `setValue` isn't misattributed as a user scroll.
    if (logView != nullptr && vbar->value() == valueBefore)
    {
        logView->ClearNextScrollUserAttribution();
    }
    event->accept();
}

void OverviewRailWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    // Debounce: a window drag fires one resize per pixel of
    // height change; each `SetBucketCount(H±1)` drops the durable
    // per-bucket match counts and forces a full find rescan.
    // Coalescing collapses the burst to one update + one rescan
    // when the drag settles. Paints during the window use the
    // previous bucket count against the current height (slight
    // stretch, visually indistinguishable); hit-testing resolves
    // against the live widget height regardless.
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
    // Cancel pending sync: `SetOverviewRailVisible(false)` drops
    // the model's bucket vector right after; a queued
    // `SyncBucketCountToHeight` would re-populate it and undo the
    // hidden-rail rebuild-cost optimisation.
    if (mBucketSyncTimer != nullptr)
    {
        mBucketSyncTimer->stop();
    }
}

void OverviewRailWidget::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    // Re-arm the model after a hide-toggle dropped its bucket
    // vector. Skip when unsized (first show before geometry
    // runs) — `resizeEvent` supersedes with the real height.
    // Show is a discrete user action and must not wait on the
    // resize debounce; cancel any pending sync to avoid a
    // double-fire on the same H.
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
    // Whole-file overview: rail top = first row, rail bottom =
    // last row, bars fill the widget height. Follows klogg /
    // VS Code minimap — vertical position is a linear projection
    // of file row index, not viewport Y. Restricting to viewport
    // Y was tried; users read it as "the rail is broken".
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
    // The visible range is best expressed via `indexAt` on the
    // table (top + bottom of the viewport). `indexAt` already
    // tolerates a null model (returns an invalid index whose
    // `.row()` is `-1`), which the row-resolution branch below
    // treats the same as "empty layout".
    if (mTableView->model() == nullptr)
    {
        return {};
    }
    // Prefer the *live* row count from the attached table's model
    // over `mModel->ProxyRowCount()`. The latter is a snapshot
    // from the last rebuild -- between rebuilds during a heavy
    // stream it can lag the true count by a batch, and the
    // indicator would size against the stale value. Fall back to
    // the cached count when the live query returns 0 (rare, but
    // guards against a torn read during teardown).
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
    // `indexAt(bottom)` returns -1 past the last row; fall back
    // to the row count so the indicator extends to the tail on
    // the last page.
    const int bottomIdxRow = mTableView->indexAt(QPoint(0, std::max(0, viewport.height() - 1))).row();
    int bottomRow = (bottomIdxRow >= 0) ? bottomIdxRow : (totalRows - 1);

    int visibleTop = (topRow >= 0) ? topRow : 0;
    bottomRow = std::max(bottomRow, visibleTop);
    // Clamp so the indicator can't run past the rail under a
    // transient row-count mismatch.
    visibleTop = std::clamp(visibleTop, 0, totalRows - 1);
    bottomRow = std::clamp(bottomRow, visibleTop, totalRows - 1);

    const int railHeight = rail.height();
    const long long yTop =
        (static_cast<long long>(visibleTop) * static_cast<long long>(railHeight)) / static_cast<long long>(totalRows);
    const long long yBottom = (static_cast<long long>(bottomRow + 1) * static_cast<long long>(railHeight)) /
                              static_cast<long long>(totalRows);
    const int naturalHeight = static_cast<int>(yBottom - yTop);
    const int indicatorHeight = std::max(naturalHeight, INDICATOR_MIN_HEIGHT_PX);
    // When the natural span is shorter than the min-height floor
    // (common on tall logs), expand around the centre of the
    // visible range so a mid-viewport row lines up with the
    // indicator's middle rather than its top edge.
    const long long yCenter = (yTop + yBottom) / 2;
    int indicatorTop = rail.top() + static_cast<int>(yCenter) - (indicatorHeight / 2);
    // Clamp so centring + min-height boost can't push the
    // indicator past either inset.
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
    // One bucket per pixel row keeps the paint math trivial
    // (fillRect at each Y). `SetBucketCount` is a no-op on a
    // matching count.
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
