#pragma once

#include "theme/system_color_scheme.hpp"
#include "theme/theme_style.hpp"

#include <loglib/support/theme.hpp>

#include <QDir>
#include <QFont>
#include <QList>
#include <QObject>
#include <QString>
#include <Qt>

#include <map>
#include <memory>
#include <optional>

class AppSettings;

/// Owns the active theme, exposes per-`LogLevel` brushes and
/// fonts to the table model, and auto-switches between Light and
/// Dark based on the OS palette.
///
/// One instance per process, constructed by `main()` after
/// `QApplication` and passed by pointer through `MainWindow` to
/// the widgets that need it (`LogModel`, `FilterEditor`,
/// `PreferencesEditor`). Connecting to `themeChanged()` keeps
/// dependent views in sync.
///
/// The chosen theme and the high contrast of the levels come from
/// `AppSettings`, and a change there is applied at once. Theme files live in `resources/themes/*.json` (read-only
/// built-ins) and `<AppDataLocation>/themes/*.json` (user files,
/// which shadow built-ins by `name`).
class ThemeControl : public QObject
{
    Q_OBJECT

public:
    /// Value of the theme preference meaning "Auto: follow the OS scheme".
    static constexpr const char *AUTO_TOKEN = "";

    /// Discover themes, resolve the active selection, and push it
    /// onto `qApp`. Construct after `QApplication` so the
    /// startup-style/font snapshot reads the real defaults.
    /// @p settings is not owned and must outlive this object.
    /// The themes of the user are the files in @p themesFolder.
    /// @p systemColorScheme decides between Light and Dark in Auto mode.
    ThemeControl(
        const AppSettings &settings,
        QDir themesFolder,
        std::unique_ptr<SystemColorScheme> systemColorScheme = SystemColorScheme::OfDesktop(),
        QObject *parent = nullptr
    );

    /// Re-run the auto-switch (e.g. after an OS dark-mode toggle).
    /// No-op when the resolved theme is unchanged.
    void Reevaluate();

    /// True while an `ApplyTheme` is in flight. `MainWindow::event`
    /// uses this to skip the table-QSS re-apply on our own
    /// self-induced `StyleChange` / `ApplicationPaletteChange`
    /// events.
    [[nodiscard]] bool IsApplyingTheme() const noexcept;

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
     * @brief Takes over the font of the program after the desktop has changed it.
     *
     * MainWindow calls it, because Qt tells only widgets about the change. Does nothing while a theme is applied, which
     * also sets that font.
     */
    void FollowApplicationFont();

    /// The theme that the user chose (empty = Auto). It is also
    /// Auto if the chosen theme does not exist any more.
    [[nodiscard]] QString ActiveSelection() const;

    /// One discovered theme entry. `fromUser` lets the UI tag
    /// user themes.
    struct ThemeListing
    {
        QString name;
        loglib::ThemeKind kind = loglib::ThemeKind::Light;
        bool fromUser = false;
    };

    /// Sorted alphabetically by name. Built-ins shadowed by a user
    /// file appear once, marked `fromUser=true`.
    [[nodiscard]] QList<ThemeListing> AvailableThemes() const;

    /// Theme by name, or nullopt if no such entry. User files
    /// shadow built-ins.
    [[nodiscard]] std::optional<loglib::Theme> Load(const QString &name) const;

    /** @brief The folder with the themes of the user. It is created if it does not exist. */
    [[nodiscard]] QDir UserThemesDir() const;

    /// Open the user themes folder in the OS file manager.
    /// Returns false on failure.
    [[nodiscard]] bool RevealUserThemesDir() const;

    /// Atomically write @p theme to `<UserThemesDir>/<name>.json`
    /// (the on-disk `name` field is set to @p name) and refresh
    /// the index. Throws `std::runtime_error` on invalid @p name
    /// (see `SanitiseThemeName`) or write failure. Does not change
    /// the active selection.
    void SaveUserTheme(const QString &name, loglib::Theme theme);

    /// Validate @p name as a safe filename basename. Rejects path
    /// separators, `..`, control characters, leading/trailing
    /// whitespace, trailing dot or space, and reserved Win32
    /// device names. Returns @p name unchanged on success, throws
    /// `std::runtime_error` on rejection.
    [[nodiscard]] static QString SanitiseThemeName(const QString &name);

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

    void LoadConfiguration();
    void DiscoverThemes();
    void ResolveAndApplyActive(bool emitWhenUnchanged);
    void ApplyTheme(const loglib::Theme &theme);
    void ApplyColorSchemeHint(const loglib::Theme &theme);

    /** @brief Works out the font of the log text again, and tells if it is another one. */
    void UpdateLogFont();

    /** @brief Works out the font of the log tables again, and tells if it is another one. */
    void UpdateTableFont();

    /// Per-name index. User-dir entries shadow built-ins.
    struct IndexEntry
    {
        loglib::Theme theme;
        bool fromUser = false;
        /// Directory the theme JSON was loaded from (`":/themes"`
        /// for built-ins, an absolute path for user themes). Used
        /// by `BuildStyleCache` to resolve relative icon paths.
        QString sourceDir;
    };
    std::map<QString, IndexEntry> mIndex;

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
    QDir mThemesFolder;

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

    /// Re-entrancy guard for `ApplyTheme`. `qApp->setPalette` /
    /// `qApp->setStyle` fire events that round-trip back through
    /// `MainWindow::event` -> `Reevaluate`.
    bool mApplyingTheme = false;

    /// Process style/font captured at the first `LoadConfiguration`,
    /// before any theme runs. Restored when a theme omits the
    /// corresponding `app.*` field, so switching themes reverts
    /// cleanly to the startup defaults. The font follows later
    /// changes of the desktop, see FollowApplicationFont.
    bool mStartupCaptured = false;
    QString mStartupStyleName;
    QFont mStartupFont;

    /** @brief The font of the log text. */
    QFont mLogFont;
    QFont mTableFont;
    qreal mTableZoom = 1.0;

    /// The Auto picker reads the scheme from here -- never from
    /// `qApp->palette()` -- so a palette we pushed can't mislead the
    /// next Auto resolution.
    std::unique_ptr<SystemColorScheme> mSystemColorScheme;
};
