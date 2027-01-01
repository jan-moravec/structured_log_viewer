#include "views/level_cell_delegate.hpp"

#include "models/log_model.hpp"
#include "theme/theme_control.hpp"
#include "views/log_table_view.hpp"

#include <loglib/core/log_level.hpp>

#include <QAbstractItemModel>
#include <QAbstractProxyModel>
#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QIcon>
#include <QModelIndex>
#include <QPaintDevice>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QRectF>
#include <QSize>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QVariant>
#include <Qt>

#include <algorithm>
#include <optional>

namespace logapp
{

namespace
{

/** The space around the icon of a level, on each side. */
struct PillMargins
{
    /** Between the edge of the cell and the pill. */
    int padding = 0;
    /** Between the edge of the pill and the icon. */
    int inset = 0;
};

/** A compact row has little height, so the margins are small. The icon would be too small to read otherwise. */
PillMargins MarginsFor(const QWidget *widget)
{
    const auto *const table = qobject_cast<const LogTableView *>(widget);
    return table != nullptr && table->CompactRows() ? PillMargins{.padding = 1, .inset = 1}
                                                    : PillMargins{.padding = 4, .inset = 2};
}

/** Returns an icon in one color. Its shape stays the same. */
QPixmap Tinted(const QIcon &icon, const QSize &size, const QPainter *target, const QColor &color)
{
    QPixmap pixmap = icon.pixmap(size, target->device()->devicePixelRatio());
    QPainter painter(&pixmap);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(pixmap.rect(), color);
    return pixmap;
}

/// Pill corner radius (squircle, matches the rest of the chrome).
constexpr qreal PILL_CORNER_RADIUS_PX = 6.0;

/// Named so clang-tidy's magic-number lint stays quiet on the
/// recurring "min diameter / centre offset" math below.
constexpr qreal TWO = 2.0;

/// Walk a proxy chain to the source `LogModel` and translate the
/// index in one pass. Returns an invalid index (and sets
/// `*outLogModel` to nullptr) when the chain root isn't a
/// `LogModel`.
QModelIndex MapToLogModelSource(const QModelIndex &index, const LogModel **outLogModel) noexcept
{
    if (outLogModel != nullptr)
    {
        *outLogModel = nullptr;
    }
    if (!index.isValid())
    {
        return {};
    }

    QModelIndex current = index;
    const QAbstractItemModel *model = current.model();
    while (model != nullptr)
    {
        if (const auto *logModel = qobject_cast<const LogModel *>(model))
        {
            if (outLogModel != nullptr)
            {
                *outLogModel = logModel;
            }
            return current;
        }
        const auto *proxy = qobject_cast<const QAbstractProxyModel *>(model);
        if (proxy == nullptr)
        {
            return {};
        }
        current = proxy->mapToSource(current);
        if (!current.isValid())
        {
            return {};
        }
        model = current.model();
    }
    return {};
}

/** Draws the colored pill with the icon of a level into a cell. The palette is the one the cell is drawn with. */
void PaintPill(
    QPainter &painter,
    const QStyleOptionViewItem &option,
    const ThemeControl &theme,
    loglib::LogLevel level,
    const QPalette &palette,
    const QStyle &style
)
{
    // The pill is the cell without its padding, and at least one diameter so that a narrow column does not draw a dot.
    const PillMargins margins = MarginsFor(option.widget);
    QRectF pillRect =
        QRectF(option.rect).adjusted(margins.padding, margins.padding, -margins.padding, -margins.padding);
    if (pillRect.width() < PILL_CORNER_RADIUS_PX * TWO)
    {
        const qreal centerX = pillRect.center().x();
        pillRect.setLeft(centerX - PILL_CORNER_RADIUS_PX);
        pillRect.setRight(centerX + PILL_CORNER_RADIUS_PX);
    }
    if (pillRect.height() < PILL_CORNER_RADIUS_PX * TWO)
    {
        const qreal centerY = pillRect.center().y();
        pillRect.setTop(centerY - PILL_CORNER_RADIUS_PX);
        pillRect.setBottom(centerY + PILL_CORNER_RADIUS_PX);
    }

    const QBrush pillBackground = theme.Style().PillBackgroundFor(level);
    if (pillBackground.style() != Qt::NoBrush)
    {
        // Clip path so anti-aliased edges stay inside the inset on
        // fractional DPRs.
        QPainterPath path;
        path.addRoundedRect(pillRect, PILL_CORNER_RADIUS_PX, PILL_CORNER_RADIUS_PX);
        painter.fillPath(path, pillBackground);
    }

    // Icon centred in the pill, sized to `PM_SmallIconSize` or
    // shrunk to fit when the pill is smaller. The cached icon was
    // already rasterised at the right DPR by ThemeStyle.
    const QIcon icon = theme.Style().IconFor(level);
    if (!icon.isNull())
    {
        const int smallIcon =
            qRound(style.pixelMetric(QStyle::PM_SmallIconSize, &option, option.widget) * theme.TableZoom());
        const qreal availableWidth = pillRect.width() - (TWO * margins.inset);
        const qreal availableHeight = pillRect.height() - (TWO * margins.inset);
        const qreal iconEdge =
            std::max<qreal>(1.0, std::min<qreal>({static_cast<qreal>(smallIcon), availableWidth, availableHeight}));
        const QRectF iconRect = QRectF(
            pillRect.center().x() - (iconEdge / TWO), pillRect.center().y() - (iconEdge / TWO), iconEdge, iconEdge
        );
        const bool isOnSelection =
            pillBackground.style() == Qt::NoBrush && option.state.testFlag(QStyle::State_Selected);
        if (isOnSelection)
        {
            // The icon has the color for its level on a plain row, which can be hard to see on the selection.
            const QColor color = palette.color(QPalette::HighlightedText);
            painter.drawPixmap(iconRect.toRect(), Tinted(icon, iconRect.size().toSize(), &painter, color));
        }
        else
        {
            // The mode for a selected icon would mix the color of the selection into that of the level.
            icon.paint(&painter, iconRect.toRect(), Qt::AlignCenter, QIcon::Normal);
        }
    }
}

} // namespace

LevelCellDelegate::LevelCellDelegate(const ThemeControl &theme, QObject *parent)
    : LogCellDelegate(parent), mTheme(&theme)
{
}

const LogModel *LevelCellDelegate::ResolveLogModel(const QAbstractItemModel *model) const noexcept
{
    // Index-free variant for `sizeHint`, which only needs the
    // model identity (not a translated index).
    const QAbstractItemModel *current = model;
    while (current != nullptr)
    {
        if (const auto *logModel = qobject_cast<const LogModel *>(current))
        {
            return logModel;
        }
        const auto *proxy = qobject_cast<const QAbstractProxyModel *>(current);
        if (proxy == nullptr)
        {
            return nullptr;
        }
        current = proxy->sourceModel();
    }
    return nullptr;
}

void LevelCellDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    // Resolve source model + source index in a single proxy-chain
    // walk; both the gate check and the level lookup need them.
    // Self-gate: anything missing -> fall through to the base
    // delegate, so install/detach order is just an optimisation.
    const LogModel *logModel = nullptr;
    const QModelIndex sourceIndex = MapToLogModelSource(index, &logModel);
    if (logModel == nullptr || !sourceIndex.isValid() || !logModel->LevelColumnInfo().ShowsIcons())
    {
        LogCellDelegate::paint(painter, option, index);
        return;
    }

    // `LevelOrUnknownAt` so an unmapped value surfaces as
    // `Unknown` (generic glyph). nullopt = truly blank cell.
    const auto level = logModel->Table().LevelOrUnknownAt(
        static_cast<size_t>(sourceIndex.row()), static_cast<size_t>(sourceIndex.column())
    );
    if (!level.has_value())
    {
        LogCellDelegate::paint(painter, option, index);
        return;
    }

    // Row chrome (tint + selection overlay) comes from the QStyle
    // so anchored rows / Level background / selection still show
    // outside the pill. Suppress the base's text + decoration by
    // clearing the fields *and* the feature flags so no text
    // sub-rect is reserved. `initStyleOption` populates the
    // model-derived fields (background, font, ...) which the view
    // leaves blank for delegates to finalise.
    QStyleOptionViewItem fillOption = option;
    initStyleOption(&fillOption, index);
    fillOption.text = QString();
    fillOption.icon = QIcon();
    fillOption.features &= ~(QStyleOptionViewItem::HasDecoration | QStyleOptionViewItem::HasDisplay);
    const QWidget *widget = option.widget;
    const QStyle *style = (widget != nullptr) ? widget->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &fillOption, painter, widget);

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    // Hard-clip so a user-shrunk column can't bleed into its
    // neighbour. `sizeHint` only resists below the icon-only
    // width; manual resizes can still go narrower.
    painter->setClipRect(option.rect);

    PaintPill(*painter, option, *mTheme, *level, fillOption.palette, *style);
    painter->restore();
    PaintAnchorStrip(painter, option, index);
}

QSize LevelCellDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    // Fall back to the base hint when icon mode is off so text
    // columns keep the historical row height + width.
    const QSize baseHint = LogCellDelegate::sizeHint(option, index);

    const LogModel *logModel = ResolveLogModel(index.model());
    if (logModel == nullptr || !logModel->LevelColumnInfo().ShowsIcons())
    {
        return baseHint;
    }

    const QWidget *widget = option.widget;
    const QStyle *style = (widget != nullptr) ? widget->style() : QApplication::style();
    const int smallIcon = qRound(style->pixelMetric(QStyle::PM_SmallIconSize, &option, widget) * mTheme->TableZoom());
    const int headerMark = style->pixelMetric(QStyle::PM_HeaderMarkSize, &option, widget);

    // Width = pill (icon + 2 insets + 2 paddings) + room for the
    // header sort chevron. Height keeps the row height of text
    // rows for visual alignment; the icon footprint is the floor.
    // Returning a narrow width lets `resizeColumnsToContents()`
    // shrink the column to the icon -- the headline visual change
    // of icon mode.
    const PillMargins margins = MarginsFor(widget);
    const int iconWidth = smallIcon + (2 * margins.inset) + (2 * margins.padding);
    const int width = iconWidth + std::max(0, headerMark);
    const int height = std::max(baseHint.height(), smallIcon + (2 * margins.padding));
    return {width, height};
}

} // namespace logapp
