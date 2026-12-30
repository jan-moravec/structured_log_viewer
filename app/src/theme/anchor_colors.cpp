#include "theme/anchor_colors.hpp"

#include "theme/theme_control.hpp"

#include <loglib/config/anchor_entry.hpp>

#include <QAction>
#include <QBrush>
#include <QColor>
#include <QCoreApplication>
#include <QMenu>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QRectF>
#include <QStyle>

#include <array>
#include <utility>

namespace logapp
{

namespace
{

/** The word for the hue of a color. */
QString HueName(const QColor &color)
{
    // Below this saturation a color looks gray, whatever its hue is.
    constexpr float GRAY_SATURATION = 0.15F;
    if (color.hslSaturationF() < GRAY_SATURATION)
    {
        return QCoreApplication::translate("AnchorColors", "Gray");
    }
    struct Hue
    {
        int below;
        const char *name;
    };
    constexpr std::array HUES = {
        Hue{.below = 12, .name = QT_TRANSLATE_NOOP("AnchorColors", "Red")},
        Hue{.below = 30, .name = QT_TRANSLATE_NOOP("AnchorColors", "Orange")},
        Hue{.below = 70, .name = QT_TRANSLATE_NOOP("AnchorColors", "Yellow")},
        Hue{.below = 160, .name = QT_TRANSLATE_NOOP("AnchorColors", "Green")},
        Hue{.below = 180, .name = QT_TRANSLATE_NOOP("AnchorColors", "Teal")},
        Hue{.below = 195, .name = QT_TRANSLATE_NOOP("AnchorColors", "Cyan")},
        Hue{.below = 250, .name = QT_TRANSLATE_NOOP("AnchorColors", "Blue")},
        Hue{.below = 300, .name = QT_TRANSLATE_NOOP("AnchorColors", "Purple")},
        Hue{.below = 345, .name = QT_TRANSLATE_NOOP("AnchorColors", "Pink")},
    };
    const int hue = color.hslHue();
    for (const Hue &candidate : HUES)
    {
        if (hue < candidate.below)
        {
            return QCoreApplication::translate("AnchorColors", candidate.name);
        }
    }
    // The hues are a circle, so the last ones are red again.
    return QCoreApplication::translate("AnchorColors", HUES.front().name);
}

} // namespace

QString AnchorColorName(const ThemeControl *theme, std::uint8_t color)
{
    QString number = QCoreApplication::translate("AnchorColors", "Color %1").arg(color + 1);
    if (theme == nullptr)
    {
        return number;
    }
    const QColor shown = theme->Style().AnchorBrushFor(color, Qt::BackgroundRole).color();
    return QCoreApplication::translate("AnchorColors", "%1 (%2)").arg(number, HueName(shown));
}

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
    painter.setBrush(theme->Style().AnchorBrushFor(color, Qt::BackgroundRole));
    painter.setPen(QPen(theme->Style().AnchorBrushFor(color, Qt::ForegroundRole).color(), 1));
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
        QAction *const entry = menu->addAction(AnchorColorIcon(theme, slot, size), AnchorColorName(theme, slot));
        entry->setCheckable(true);
        entry->setChecked(current == slot);
        entries.append(entry);
    }
    return entries;
}

} // namespace logapp
