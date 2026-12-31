/**
 * @brief Calculations with colors, such as how well two of them stand out from each other.
 *
 * Widgets use these to draw text and marks that can be read on light and on dark themes. The functions know nothing
 * about themes: the caller passes the colors that it draws on.
 */
#pragma once

#include <QColor>
#include <QString>

namespace logapp
{

/** @brief The lowest contrast at which WCAG considers bars, frames and lines visible. */
inline constexpr double SHAPE_CONTRAST = 3.0;

/** @brief Returns whether the ITU-R BT.601 luma of the color is below mid-gray. It decides what a dark surface is. */
[[nodiscard]] bool IsDarkColor(const QColor &color) noexcept;

/**
 * @brief Returns how well two colors stand out from each other, from 1 for equal ones to 21 for black on white.
 *
 * It is the contrast ratio of the WCAG guideline, which asks for 4.5 for text and for 3 for bars and lines.
 * Transparency is ignored.
 */
[[nodiscard]] double ContrastRatio(const QColor &first, const QColor &second) noexcept;

/** @brief Returns black or white, whichever is easier to read. It has a contrast of at least 4.5 on any color. */
[[nodiscard]] QColor ReadableTextOn(const QColor &background) noexcept;

/**
 * @brief Returns the color, made lighter or darker until it has the wanted contrast to a surface.
 *
 * A color that has the contrast already stays as it is. If no lightness is enough, the result is black or white,
 * whichever can be read. It is so as well for black and white themselves, which have no color to keep.
 */
[[nodiscard]] QColor WithContrast(const QColor &color, const QColor &surface, double contrast);

/**
 * @brief Returns the color for error text on a surface, as #RRGGBB for a style sheet or rich text.
 *
 * It is readable on light and dark themes, so use it instead of a fixed red.
 */
[[nodiscard]] QString ErrorTextColorHex(const QColor &surface);

/** @brief Colors of text that a search found. */
struct MatchColors
{
    QColor background;
    QColor text;
};

/**
 * @brief Returns the colors that mark found text on a surface.
 *
 * The mark is bright on light and on dark themes, and its text is dark. It stands out from selected rows and from
 * rows with the color of a level, which are pale or dark.
 */
[[nodiscard]] MatchColors MatchColorsFor(const QColor &surface);

} // namespace logapp
