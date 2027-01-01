/**
 * @brief The look of a theme for the length of one test.
 *
 * Only tests about the look need it. It takes the style, the palette and the font of the application back afterwards,
 * so that the next test starts with what this one found.
 */
#pragma once

#include "theme/application_appearance.hpp"
#include "theme/dark_outline_style.hpp"
#include "theme/theme_control.hpp"

#include <QApplication>
#include <QFont>
#include <QPalette>
#include <QString>
#include <QStyle>
#include <QStyleFactory>

using namespace logapp;

namespace apptest_support
{

/** @brief An ApplicationAppearance that takes its changes back. */
class ScopedAppearance
{
public:
    /** @brief Applies the theme, and keeps applying it until this object ends. */
    explicit ScopedAppearance(ThemeControl &theme)
        : mStyle(StyleName(QApplication::style())),
          mPalette(QApplication::palette()),
          mFont(QApplication::font()),
          mAppearance(theme)
    {
    }

    ~ScopedAppearance()
    {
        if (StyleName(QApplication::style()).compare(mStyle, Qt::CaseInsensitive) != 0)
        {
            if (QStyle *const style = QStyleFactory::create(mStyle); style != nullptr)
            {
                QApplication::setStyle(style);
            }
        }
        QApplication::setPalette(mPalette);
        QApplication::setFont(mFont);
    }

    ScopedAppearance(const ScopedAppearance &) = delete;
    ScopedAppearance &operator=(const ScopedAppearance &) = delete;
    ScopedAppearance(ScopedAppearance &&) = delete;
    ScopedAppearance &operator=(ScopedAppearance &&) = delete;

    /** @brief The part that watches the application. */
    [[nodiscard]] ApplicationAppearance &Appearance()
    {
        return mAppearance;
    }

private:
    QString mStyle;
    QPalette mPalette;
    QFont mFont;
    ApplicationAppearance mAppearance;
};

} // namespace apptest_support
