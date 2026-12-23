/**
 * @brief Fusion style with checkbox outlines that are visible in dark themes.
 *
 * Fusion derives the outline of a checkbox from the window color and offers no palette role for it. In a dark theme the
 * outline is then almost the same color as the window, and an empty checkbox disappears. DarkOutlineStyle lets Fusion
 * draw the checkbox and draws a clearer outline on top.
 *
 * ThemeControl installs it for every theme that asks for Fusion.
 */
#pragma once

#include <QProxyStyle>
#include <QString>

class QPainter;
class QStyle;
class QStyleOption;
class QWidget;

/** @brief Draws like Fusion, except for the outline of checkboxes on a dark window. */
class DarkOutlineStyle : public QProxyStyle
{
public:
    DarkOutlineStyle();

    void drawPrimitive(
        PrimitiveElement element, const QStyleOption *option, QPainter *painter, const QWidget *widget = nullptr
    ) const override;
};

/**
 * @brief Returns the name of a style, looking through DarkOutlineStyle.
 *
 * Use this instead of the name of the application style. A proxy style has no name of its own.
 */
[[nodiscard]] QString StyleName(const QStyle *style);
