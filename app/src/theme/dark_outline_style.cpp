#include "theme/dark_outline_style.hpp"

#include "theme/icon_loader.hpp"
#include "theme/theme_control.hpp"

#include <QColor>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QRect>
#include <QRectF>
#include <QString>
#include <QStyle>
#include <QStyleOption>

#include <algorithm>

namespace
{

/** Share of the text color in a muted color. Enough for a contrast of 3:1 in every built-in dark theme. */
constexpr float MUTED_TEXT_SHARE = 0.7F;

/** A color between the text and the window, for things that should be visible but not stand out. */
QColor MutedTextColor(const QPalette &palette)
{
    const QColor text = palette.color(QPalette::WindowText);
    const QColor window = palette.color(QPalette::Window);
    const auto mix = [](float a, float b) { return (a * MUTED_TEXT_SHARE) + (b * (1.0F - MUTED_TEXT_SHARE)); };
    return QColor::fromRgbF(
        mix(text.redF(), window.redF()), mix(text.greenF(), window.greenF()), mix(text.blueF(), window.blueF())
    );
}

void DrawCloseButton(const QStyleOption &option, QPainter &painter)
{
    const bool pointedAt =
        option.state.testFlag(QStyle::State_MouseOver) && option.state.testFlag(QStyle::State_Enabled);
    const QColor color = pointedAt ? QColor(ThemeControl::ErrorTextColorHex(option.palette.color(QPalette::Window)))
                                   : MutedTextColor(option.palette);
    const int size = std::min(option.rect.width(), option.rect.height());
    const QPixmap cross = icon_loader::MakeThemedPixmap(
        QStringLiteral(":/icons/x.svg"), color, size, painter.device()->devicePixelRatioF()
    );
    QRect target(0, 0, size, size);
    target.moveCenter(option.rect.center());
    painter.drawPixmap(target, cross);
}

} // namespace

DarkOutlineStyle::DarkOutlineStyle()
    : QProxyStyle(QStringLiteral("fusion"))
{
}

void DarkOutlineStyle::drawPrimitive(
    PrimitiveElement element, const QStyleOption *option, QPainter *painter, const QWidget *widget
) const
{
    if (element == PE_IndicatorTabClose && option != nullptr && painter != nullptr)
    {
        DrawCloseButton(*option, *painter);
        return;
    }
    QProxyStyle::drawPrimitive(element, option, painter, widget);
    if (element != PE_IndicatorCheckBox || option == nullptr || painter == nullptr)
    {
        return;
    }
    const bool darkWindow =
        option->palette.color(QPalette::Window).lightnessF() < option->palette.color(QPalette::WindowText).lightnessF();
    // Fusion marks keyboard focus with its own outline color.
    const bool showsFocus = option->state.testFlag(State_HasFocus) && option->state.testFlag(State_KeyboardFocusChange);
    if (!darkWindow || showsFocus)
    {
        return;
    }
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(QPen(MutedTextColor(option->palette), 1));
    painter->setBrush(Qt::NoBrush);
    // Half a pixel in, so the line covers whole pixels and lies on the outline that Fusion drew.
    constexpr qreal HALF_PIXEL = 0.5;
    painter->drawRect(QRectF(option->rect).adjusted(HALF_PIXEL, HALF_PIXEL, -HALF_PIXEL, -HALF_PIXEL));
    painter->restore();
}

QString StyleName(const QStyle *style)
{
    if (const auto *outlined = dynamic_cast<const DarkOutlineStyle *>(style); outlined != nullptr)
    {
        style = outlined->baseStyle();
    }
    return style != nullptr ? style->name() : QString();
}
