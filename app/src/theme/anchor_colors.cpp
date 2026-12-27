#include "theme/anchor_colors.hpp"

#include "theme/theme_control.hpp"

#include <loglib/config/anchor_entry.hpp>

#include <QAction>
#include <QBrush>
#include <QCoreApplication>
#include <QMenu>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QRectF>
#include <QStyle>

#include <utility>

namespace logapp
{

QIcon AnchorColorIcon(const ThemeControl *theme, std::uint8_t color, int size)
{
    if (theme == nullptr)
    {
        return {};
    }
    constexpr qreal BORDER = 0.5;
    constexpr qreal CORNER_RADIUS = 3.0;
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(theme->AnchorBrushFor(color, Qt::BackgroundRole));
    painter.setPen(QPen(theme->AnchorBrushFor(color, Qt::ForegroundRole).color(), 1));
    painter.drawRoundedRect(QRectF(BORDER, BORDER, size - 1, size - 1), CORNER_RADIUS, CORNER_RADIUS);
    painter.end();
    return {pixmap};
}

QList<QAction *> AppendAnchorColors(QMenu *menu, const ThemeControl *theme, std::optional<std::uint8_t> current)
{
    const int size = menu->style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, menu);
    QList<QAction *> entries;
    for (int color = 0; std::cmp_less(color, loglib::ANCHOR_PALETTE_SIZE); ++color)
    {
        const auto slot = static_cast<std::uint8_t>(color);
        QAction *const entry = menu->addAction(
            AnchorColorIcon(theme, slot, size), QCoreApplication::translate("AnchorColors", "Color %1").arg(color + 1)
        );
        entry->setCheckable(true);
        entry->setChecked(current == slot);
        entries.append(entry);
    }
    return entries;
}

} // namespace logapp
