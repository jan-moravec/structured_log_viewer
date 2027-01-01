/**
 * @brief Draws the icons of the program in a color that fits the theme.
 *
 * The icons are line drawings in SVG resources. Their own color is replaced, so that one file serves light and dark
 * themes. ThemedIcons paints the icons of a window with these functions, and widgets with icons of their own call them
 * too. A drawing that cannot be loaded gives an empty pixmap or icon, so a button keeps its text.
 */
#pragma once

#include <QIcon>
#include <QPixmap>

class QString;
class QColor;
class QWidget;

namespace logapp
{

/**
 * @brief The color and size of an icon, as they fit the widget that shows it.
 *
 * Resolve them once to paint several pixmaps for one widget, such as both states of a checkable action.
 */
struct IconRenderParams
{
    QColor tint;
    int sizePx = 0;
    qreal devicePixelRatio = 1.0;
};

/**
 * @brief Returns the color and size for an icon that a widget shows.
 *
 * The color is that of the window text of the widget. The size is the icon size of a toolbar, and else the large icon
 * size of the style.
 *
 * @param anchor The widget, or null for the colors and style of the application.
 */
[[nodiscard]] IconRenderParams ResolveAnchorIconParams(const QWidget *anchor);

/**
 * @brief Paints a drawing in one color. Returns a null pixmap if the resource cannot be loaded.
 *
 * @param sizePx The edge length in logical pixels. A very small one is raised to a size at which the drawing can still
 * be seen.
 */
[[nodiscard]] QPixmap MakeThemedPixmap(
    const QString &resourcePath, const QColor &tintColor, int sizePx, qreal devicePixelRatio
);

/** @brief Like MakeThemedPixmap, as an icon with that one pixmap. */
[[nodiscard]] QIcon MakeThemedIcon(
    const QString &resourcePath, const QColor &tintColor, int sizePx, qreal devicePixelRatio
);

/** @brief Paints a drawing with the color and size that ResolveAnchorIconParams gives for a widget. */
[[nodiscard]] QIcon MakeThemedIcon(const QString &resourcePath, const QWidget *anchor);

} // namespace logapp
