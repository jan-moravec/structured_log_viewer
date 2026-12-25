#include "theme/dark_outline_style.hpp"

#include <QColor>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QRectF>
#include <QStyle>
#include <QStyleOption>

namespace
{

/** Share of the text color in the outline. Enough for a contrast of 3:1 in every built-in dark theme. */
constexpr float OUTLINE_TEXT_SHARE = 0.7F;

QColor OutlineColor(const QPalette &palette)
{
    const QColor text = palette.color(QPalette::WindowText);
    const QColor window = palette.color(QPalette::Window);
    const auto mix = [](float a, float b) { return (a * OUTLINE_TEXT_SHARE) + (b * (1.0F - OUTLINE_TEXT_SHARE)); };
    return QColor::fromRgbF(
        mix(text.redF(), window.redF()), mix(text.greenF(), window.greenF()), mix(text.blueF(), window.blueF())
    );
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
    painter->setPen(QPen(OutlineColor(option->palette), 1));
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
