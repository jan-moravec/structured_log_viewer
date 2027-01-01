/**
 * @brief Keeps the active theme of the program and the fonts of the log.
 *
 * Widgets and models take their colors, fonts and icons from here, and repaint when it announces a change. It reads the
 * preferences, picks a theme from ThemeStore and builds its ThemeStyle. ApplicationAppearance applies the theme to the
 * application.
 */
#pragma once

#include "theme/system_color_scheme.hpp"
#include "theme/theme_store.hpp"
#include "theme/theme_style.hpp"

#include <loglib/support/theme.hpp>

#include <QDir>
#include <QFont>
#include <QObject>
#include <QString>
#include <Qt>

#include <memory>
#include <optional>

namespace logapp
{

class AppSettings;

/**
 * @brief Knows the active theme and the fonts of the log, and announces when they change.
 *
 * The chosen theme, the contrast of the levels, the font of the log and the zoom come from AppSettings, and a change
 * there is applied at once. Without a chosen theme, the active one is light or dark like the desktop. ThemeStore has
 * the themes.
 *
 * It does not change the application: ApplicationAppearance applies the theme, and tells this class about changes of
 * the desktop. It only overrides the color scheme of the desktop for a chosen theme.
 */
class ThemeControl : public QObject
{
    Q_OBJECT

public:
    /** @brief The value of the theme preference that stands for Auto, which follows the desktop. */
    static constexpr const char *AUTO_TOKEN = "";

    /**
     * @brief Reads the themes and picks the active one.
     *
     * @param settings Not owned, and must outlive this object.
     * @param themesFolder The folder with the themes of the user.
     * @param desktopFont The font of the desktop, which a theme without a font keeps.
     * @param systemColorScheme Tells whether the desktop is light or dark.
     */
    ThemeControl(
        const AppSettings &settings,
        const QDir &themesFolder,
        QFont desktopFont,
        std::unique_ptr<SystemColorScheme> systemColorScheme = SystemColorScheme::OfDesktop(),
        QObject *parent = nullptr
    );

    /** @brief Picks the light or dark theme again after the desktop may have changed. Keeps a chosen theme. */
    void Reevaluate();

    /** @brief Reads the theme files again and applies the active theme if it changed. */
    void ReloadAll();

    /** @brief The theme in use, which with Auto is the light or the dark one. */
    [[nodiscard]] const loglib::Theme &Active() const;

    /**
     * @brief The brushes, fonts and icons of the active theme.
     *
     * Ask again after themeChanged, because the object is built anew.
     */
    [[nodiscard]] const ThemeStyle &Style() const;

    /** @brief Returns the font of all log text. See log_font.hpp for where it comes from. */
    [[nodiscard]] const QFont &LogFont() const noexcept;

    /** @brief Returns the font of the log tables, which is the log font at the size that the user zoomed to. */
    [[nodiscard]] const QFont &TableFont() const noexcept;

    /** @brief Returns how much larger than usual the log tables are. 1 is the usual size. */
    [[nodiscard]] qreal TableZoom() const noexcept;

    /**
     * @brief Returns the font of the application with the active theme: the font of the desktop, with the family and
     * size that the theme names.
     */
    [[nodiscard]] QFont ApplicationFont() const;

    /** @brief Takes over a new font of the desktop. */
    void SetDesktopFont(const QFont &font);

    /** @brief The name of the theme that the user chose. Empty for Auto, and if the chosen theme does not exist. */
    [[nodiscard]] QString ActiveSelection() const;

    /** @brief The themes to choose from, and their folder. */
    [[nodiscard]] const ThemeStore &Themes() const noexcept;

    /**
     * @brief Saves a theme of the user and reads the themes again. It does not change the chosen theme.
     *
     * If the theme has the name of the active one, the new content takes effect at once.
     *
     * @throws std::runtime_error If the name cannot be used as a file name, or if the file cannot be written.
     */
    void SaveUserTheme(const QString &name, loglib::Theme theme);

signals:
    /** @brief The active theme or its style is another one now. Take the colors and icons again. */
    void themeChanged();

    /** @brief The font of the log text is another one now. */
    void logFontChanged();

    /** @brief The font of the log tables is another one now, or has another size. */
    void tableFontChanged();

private:
    /** @brief Takes over the theme preference and applies it. */
    void SetActiveSelection(const QString &nameOrAuto);

    /** @brief Takes over the high contrast preference. Announces a change if the theme has strong level colors. */
    void SetHighContrast(bool on);

    /**
     * @brief Finds the active theme for the choice of the user and announces it if it is another one.
     *
     * @param emitWhenUnchanged Also announces a theme with the same name if its content changed.
     */
    void ResolveAndApplyActive(bool emitWhenUnchanged);

    /** @brief Makes the desktop scheme match a chosen theme. With Auto, the desktop decides. */
    void ApplyColorSchemeHint(const loglib::Theme &theme);

    /** @brief Works out the font of the log text again, and announces another one. */
    void UpdateLogFont();

    /** @brief Works out the font of the log tables again, and announces another one. */
    void UpdateTableFont();

    /** @brief Works out the font of the log text, and returns whether it is another one. */
    [[nodiscard]] bool TakeLogFont();

    /** @brief Works out the font of the log tables, and returns whether it is another one. */
    [[nodiscard]] bool TakeTableFont();

    loglib::Theme mActive;
    QString mActiveName;
    /** @brief The folder of the active theme, for icons that it names relative to it. */
    QString mActiveSourceDir;
    /** @brief Whether the active theme is one of the user, which has other rules for the paths of its icons. */
    bool mActiveFromUser = false;

    const AppSettings &mSettings;
    ThemeStore mThemes;

    /** @brief The name of the chosen theme, or empty for Auto. */
    QString mActiveSelection;

    /**
     * @brief The choice when a theme was last applied.
     *
     * It shows a change between Auto and a chosen theme that leads to the same theme, but needs another desktop scheme.
     */
    QString mAppliedSelection;

    /** @brief Whether rows use the strong level colors. */
    bool mHighContrast = false;

    /** @brief The style of the active theme, or none until something asks for it. */
    mutable std::optional<ThemeStyle> mStyle;

    QFont mDesktopFont;

    /** @brief The font of the log text. */
    QFont mLogFont;
    QFont mTableFont;
    qreal mTableZoom = 1.0;

    /** @brief Tells Auto the scheme of the desktop. The application palette cannot, because it has the theme colors. */
    std::unique_ptr<SystemColorScheme> mSystemColorScheme;
};

} // namespace logapp
