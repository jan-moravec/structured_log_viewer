#include "theme/color_math.hpp"

#include <QLatin1String>

#include <algorithm>
#include <cmath>

namespace
{

/** The brightness of a color as people see it, from 0 to 1. The formula and its numbers are those of WCAG 2. */
double RelativeLuminance(const QColor &color) noexcept
{
    const auto linear = [](double channel) {
        // NOLINTBEGIN(readability-magic-numbers, cppcoreguidelines-avoid-magic-numbers)
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
        // NOLINTEND(readability-magic-numbers, cppcoreguidelines-avoid-magic-numbers)
    };
    constexpr double RED_WEIGHT = 0.2126;
    constexpr double GREEN_WEIGHT = 0.7152;
    constexpr double BLUE_WEIGHT = 0.0722;
    return (RED_WEIGHT * linear(color.redF())) + (GREEN_WEIGHT * linear(color.greenF())) +
           (BLUE_WEIGHT * linear(color.blueF()));
}

} // namespace

bool logapp::IsDarkColor(const QColor &color) noexcept
{
    // ITU-R BT.601 luma (0.299*R + 0.587*G + 0.114*B) against mid-gray.
    constexpr int RED_WEIGHT = 299;
    constexpr int GREEN_WEIGHT = 587;
    constexpr int BLUE_WEIGHT = 114;
    constexpr int WEIGHT_DENOMINATOR = 1000;
    constexpr int MID_GRAY_BRIGHTNESS = 128;
    const int brightness =
        ((color.red() * RED_WEIGHT) + (color.green() * GREEN_WEIGHT) + (color.blue() * BLUE_WEIGHT)) /
        WEIGHT_DENOMINATOR;
    return brightness < MID_GRAY_BRIGHTNESS;
}

double logapp::ContrastRatio(const QColor &first, const QColor &second) noexcept
{
    constexpr double AMBIENT_LIGHT = 0.05;
    const auto [darker, lighter] = std::minmax({RelativeLuminance(first), RelativeLuminance(second)});
    return (lighter + AMBIENT_LIGHT) / (darker + AMBIENT_LIGHT);
}

QColor logapp::ReadableTextOn(const QColor &background) noexcept
{
    const QColor black(Qt::black);
    const QColor white(Qt::white);
    return ContrastRatio(black, background) > ContrastRatio(white, background) ? black : white;
}

QColor logapp::WithContrast(const QColor &color, const QColor &surface, double contrast)
{
    // Compare what is painted, which has eight bits for each channel.
    QColor result(color.rgb());
    const float step = ReadableTextOn(surface) == QColor(Qt::white) ? 0.01F : -0.01F;
    float lightness = result.lightnessF();
    while (ContrastRatio(result, surface) < contrast && lightness > 0.0F && lightness < 1.0F)
    {
        lightness = std::clamp(lightness + step, 0.0F, 1.0F);
        const QColor original(color.rgb());
        // A gray has no hue, which Qt gives as a negative number.
        const float hue = std::max(original.hslHueF(), 0.0F);
        result = QColor(QColor::fromHslF(hue, original.hslSaturationF(), lightness).rgb());
    }
    return ContrastRatio(result, surface) >= contrast ? result : ReadableTextOn(surface);
}

QString logapp::ErrorTextColorHex(const QColor &surface)
{
    return IsDarkColor(surface) ? QStringLiteral("#FF8A80") : QStringLiteral("#C62828");
}

logapp::MatchColors logapp::MatchColorsFor(const QColor &surface)
{
    // A light surface needs a stronger color, because yellow is close to white.
    const auto *const background = IsDarkColor(surface) ? "#FFD54F" : "#FFC107";
    return {.background = QColor(QLatin1String(background)), .text = QColor(QStringLiteral("#1A1A1A"))};
}
