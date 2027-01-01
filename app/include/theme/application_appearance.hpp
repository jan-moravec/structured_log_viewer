/**
 * @brief Gives the application the look of the active theme.
 *
 * This is the only part that sets the style, the palette, the font and the icon of the application. It applies a theme
 * when ThemeControl announces one, and it watches the application for changes that the desktop makes. So a ThemeControl
 * can be used without changing the look of the program.
 *
 * Create it right after the theme and before any window, so that a new theme is applied before the widgets hear about
 * it.
 */
#pragma once

#include <QFont>
#include <QObject>
#include <QString>

namespace logapp
{

class ThemeControl;

/** @brief Applies themes to the QApplication, and tells the theme about changes of the desktop. */
class ApplicationAppearance : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief Applies the active theme.
     * @param theme Not owned, and must outlive this object. It was created with the font that the application has now.
     */
    explicit ApplicationAppearance(ThemeControl &theme, QObject *parent = nullptr);

    /** @brief Notices that the desktop may have changed. */
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void Apply();
    void ApplyStyle();
    void ApplyFont();

    /**
     * @brief Asks the theme to follow the desktop.
     *
     * Qt sends the same events to every widget, and also after this class has set a palette or a font. So an event only
     * asks for one such check, which runs when the event loop is free again.
     */
    void CheckDesktop();

    ThemeControl &mTheme;
    /** @brief The style at the start, for themes that name none. */
    QString mStartupStyle;
    /** @brief The font of the application after this class last set it. Any other font comes from the desktop. */
    QFont mFont;
    bool mCheckWaits = false;
};

} // namespace logapp
