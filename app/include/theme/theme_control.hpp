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
    /// Value of the theme preference meaning "Auto: follow the OS scheme".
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
        QDir themesFolder,
        const QFont &desktopFont,
        std::unique_ptr<SystemColorScheme> systemColorScheme = SystemColorScheme::OfDesktop(),
        QObject *parent = nullptr
    );

    /** @brief Picks the light or dark theme again after the desktop may have changed. Keeps a chosen theme. */
    void Reevaluate();

    /// Re-scan disk and re-resolve. Surfaced by the Preferences
    /// "Reload themes from disk" button.
    void ReloadAll();

    /// Currently resolved theme.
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

    /// The theme that the user chose (empty = Auto). It is also
    /// Auto if the chosen theme does not exist any more.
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
    /// Emitted when the resolved active theme changes. Receivers
    /// should refresh per-cell brushes and table chrome.
    void themeChanged();

    /** @brief The font of the log text is another one now. */
    void logFontChanged();

    /** @brief The font of the log tables is another one now, or has another size. */
    void tableFontChanged();

private:
    /// Take over the theme preference and apply it.
    void SetActiveSelection(const QString &nameOrAuto);

    /// Take over the high contrast preference and apply it. Rebuilds
    /// the style cache and emits `themeChanged()` if the theme has
    /// strong level colours.
    void SetHighContrast(bool on);

    void ResolveAndApplyActive(bool emitWhenUnchanged);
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
    /// Source directory of the active theme, cached for icon-path
    /// resolution in `BuildStyleCache`.
    QString mActiveSourceDir;
    /// True iff the active theme came from `UserThemesDir()`.
    /// Gates the user-only path rules (absolute paths allowed,
    /// parent-traversal rejected).
    bool mActiveFromUser = false;

    const AppSettings &mSettings;
    ThemeStore mThemes;

    /// The chosen theme (empty = Auto).
    QString mActiveSelection;

    /// Selection in effect during the last `ApplyTheme`. Compared
    /// against `mActiveSelection` so a Force<->Auto flip that
    /// keeps the same resolved theme still re-runs the
    /// colour-scheme hint.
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

    /// The Auto picker reads the scheme from here -- never from
    /// `qApp->palette()` -- so a palette we pushed can't mislead the
    /// next Auto resolution.
    std::unique_ptr<SystemColorScheme> mSystemColorScheme;
};
