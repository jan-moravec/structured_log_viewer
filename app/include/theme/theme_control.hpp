#pragma once

#include "theme/system_color_scheme.hpp"

#include <loglib/config/anchor_entry.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/support/theme.hpp>

#include <QBrush>
#include <QDir>
#include <QFont>
#include <QIcon>
#include <QList>
#include <QObject>
#include <QString>
#include <Qt>

#include <array>
#include <map>
#include <memory>
#include <optional>

class AppSettings;
class QColor;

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
    /// @p systemColorScheme decides between Light and Dark in Auto mode.
    explicit ThemeControl(
        const AppSettings &settings,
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

    /// Cached brushes / fonts for `LogModel::data()`. Returns an
    /// invalid brush when the theme doesn't style @p level, which
    /// the model converts to "use palette default".
    [[nodiscard]] QBrush ForegroundFor(loglib::LogLevel level) const noexcept;
    [[nodiscard]] QBrush BackgroundFor(loglib::LogLevel level) const noexcept;

    /**
     * @brief Returns the color of a level in the histogram and the overview rail.
     *
     * Warnings and errors are strong and the other levels are pale, so that a few errors among many rows stand out. A
     * theme can choose the colors. If it does not, they come from the text colors of the levels and the muted text.
     */
    [[nodiscard]] QColor ChartColorFor(loglib::LogLevel level) const noexcept;

    /**
     * @brief Returns bold and italic of a level, as the theme sets them.
     *
     * Nothing else is set in the font, so a cell takes the family and the size from its table. A level without a style
     * gets a font that changes nothing. Painting asks for every cell, so check HasFontStyle first.
     */
    [[nodiscard]] QFont FontFor(loglib::LogLevel level) const noexcept;

    /// True iff the active theme sets bold or italic for @p level.
    [[nodiscard]] bool HasFontStyle(loglib::LogLevel level) const noexcept;

    /// True iff *any* level sets bold or italic. Lets the model
    /// skip the per-cell `FontRole` resolve when no theme entry
    /// changes the font.
    [[nodiscard]] bool HasAnyFontStyle() const noexcept;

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

    /**
     * @brief Returns the row color of an anchor for the background role, and black or white for the foreground role.
     *
     * Any other role and a color that does not exist give a brush without a color, so that the caller goes on with its
     * usual colors.
     */
    [[nodiscard]] QBrush AnchorBrushFor(std::uint8_t colorIndex, int role) const noexcept;

    /// Cached highlight-rule brush for @p slotIndex (1-indexed:
    /// 1..`HIGHLIGHT_PALETTE_SIZE`). @p role must be
    /// `Qt::BackgroundRole` or `Qt::ForegroundRole`. Slot 0
    /// ("inherit") and out-of-range values return an invalid brush.
    /// Each slot carries an independent fg/bg pair; the built-in
    /// fallback palette fills what the theme leaves empty.
    [[nodiscard]] QBrush HighlightBrushFor(std::uint8_t slotIndex, int role) const noexcept;

    /// True iff the active theme ships a `levelColumnOverride`.
    /// The single bool every consumer reads to decide "icon mode?".
    [[nodiscard]] bool HasLevelColumnOverride() const noexcept;

    /// True iff the active theme ships a non-empty
    /// `levelsHighContrast` map. The Preferences dialog greys out
    /// the high-contrast checkbox when this is false.
    [[nodiscard]] bool HasLevelsHighContrast() const noexcept;

    /// Whether rows use the strong level colours, if the theme has some.
    [[nodiscard]] bool IsHighContrast() const noexcept;

    /// Cached icon for @p level. Null when the theme has no icon
    /// for it or when icon mode is off.
    [[nodiscard]] QIcon IconFor(loglib::LogLevel level) const noexcept;

    /// Pill background for @p level. Invalid brush when the theme
    /// omits `pillBackground` for this level (the delegate then
    /// skips the pill and paints the icon over the row fill).
    [[nodiscard]] QBrush PillBackgroundFor(loglib::LogLevel level) const noexcept;

    /// Pill foreground for @p level (tints the icon). Resolution
    /// chain: `override.pillForeground` -> `LevelStyle::foreground`
    /// -> `QPalette::WindowText`. Always valid in icon mode.
    [[nodiscard]] QBrush PillForegroundFor(loglib::LogLevel level) const noexcept;

    /// Theme's header-text override (`Column::header` fallback when
    /// nullopt). Empty `QString` means "render no header text".
    /// When a `headerIcon` is also set and this is nullopt,
    /// `LogModel::headerData` suppresses the text so the icon
    /// stands alone.
    [[nodiscard]] std::optional<QString> LevelColumnHeaderTextOverride() const;

    /// Theme's header-icon override. Null when not set; callers
    /// fall back to the existing warning > funnel > nothing
    /// `DecorationRole` priority.
    [[nodiscard]] QIcon LevelColumnHeaderIcon() const;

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

    /// `<AppDataLocation>/themes`, created on demand. Falls back
    /// to `<temp>/StructuredLogViewer/themes` if AppData is empty.
    static QDir UserThemesDir();

    /// Open the user themes folder in the OS file manager.
    /// Returns false on failure.
    static bool RevealUserThemesDir();

    /// Atomically write @p theme to `<UserThemesDir>/<name>.json`
    /// (the on-disk `name` field is set to @p name) and refresh
    /// the index. Throws `std::runtime_error` on invalid @p name
    /// (see `SanitiseThemeName`) or write failure. Does not change
    /// the active selection.
    void SaveUserTheme(const QString &name, loglib::Theme theme);

    /// True iff @p color has an ITU-R BT.601 luma below mid-grey.
    /// Single source of truth for "is this surface dark?".
    [[nodiscard]] static bool IsDarkColor(const QColor &color) noexcept;

    /**
     * @brief Returns how well two colors stand out from each other, from 1 for equal ones to 21 for black on white.
     *
     * It is the contrast ratio of the WCAG guideline, which asks for 4.5 for text and for 3 for bars and lines.
     * Transparency is ignored.
     */
    [[nodiscard]] static double ContrastRatio(const QColor &first, const QColor &second) noexcept;

    /** @brief Returns black or white, whichever is easier to read. It has a contrast of at least 4.5 on any color. */
    [[nodiscard]] static QColor ReadableTextOn(const QColor &background) noexcept;

    /**
     * @brief Returns the color, made lighter or darker until it has the wanted contrast to a surface.
     *
     * A color that has the contrast already stays as it is. If no lightness is enough, the result is black or white.
     */
    [[nodiscard]] static QColor WithContrast(const QColor &color, const QColor &surface, double contrast);

    /** @brief The lowest contrast at which WCAG considers bars, frames and lines visible. */
    static constexpr double SHAPE_CONTRAST = 3.0;

    /// The color for error text on @p surface, as `#RRGGBB` for a style
    /// sheet or rich text. It is readable on light and dark themes, so
    /// use it instead of a fixed red.
    [[nodiscard]] static QString ErrorTextColorHex(const QColor &surface);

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
    [[nodiscard]] static MatchColors MatchColorsFor(const QColor &surface);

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
    void ApplyPalette(const loglib::Theme &theme);
    void BuildStyleCache(const loglib::Theme &theme);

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

    /// The chosen theme (empty = Auto).
    QString mActiveSelection;

    /// Selection in effect during the last `ApplyTheme`. Compared
    /// against `mActiveSelection` so a Force<->Auto flip that
    /// keeps the same resolved theme still re-runs the
    /// colour-scheme hint.
    QString mAppliedSelection;

    /// Per-`LogLevel` style cache, indexed by enum value
    /// (`Unknown=0 .. Fatal=6`).
    static constexpr size_t LEVEL_SLOTS = 7;
    std::array<QBrush, LEVEL_SLOTS> mForeground;
    std::array<QBrush, LEVEL_SLOTS> mBackground;
    std::array<QColor, LEVEL_SLOTS> mChartColors;
    std::array<QFont, LEVEL_SLOTS> mFonts;
    std::array<bool, LEVEL_SLOTS> mBold{};
    std::array<bool, LEVEL_SLOTS> mItalic{};

    /// Per-anchor-slot brush cache. Built by `BuildStyleCache` from
    /// `theme.anchorPalette`, with the built-in palette filling gaps.
    std::array<QBrush, loglib::ANCHOR_PALETTE_SIZE> mAnchorBackground;
    std::array<QBrush, loglib::ANCHOR_PALETTE_SIZE> mAnchorForeground;

    /// Highlight-slot brush cache; `mHighlight*[i]` corresponds to
    /// `HighlightStyle::*Index == i + 1` (slot 0 = inherit). Built
    /// by `BuildStyleCache` with a fallback palette for missing
    /// entries.
    std::array<QBrush, loglib::HIGHLIGHT_PALETTE_SIZE> mHighlightBackground;
    std::array<QBrush, loglib::HIGHLIGHT_PALETTE_SIZE> mHighlightForeground;

    /// Mirrors `theme.levelColumnOverride.has_value()`.
    bool mHasLevelColumnOverride = false;

    /// Mirrors `!theme.levelsHighContrast.empty()`. Refreshed by
    /// `BuildStyleCache`.
    bool mHasLevelsHighContrast = false;

    /// Mirrors the high contrast preference. Drives the
    /// per-level resolution in `BuildStyleCache`.
    bool mHighContrast = false;

    /// Header-text override; `nullopt` falls back to
    /// `Column::header`. Empty string is preserved (= "no text").
    std::optional<QString> mLevelColumnHeaderText;

    /// Header identity icon; null when the theme didn't set
    /// `headerIcon`.
    QIcon mLevelColumnHeaderIcon;

    /// Per-`LogLevel` icon cache. Null = no icon for this level.
    std::array<QIcon, LEVEL_SLOTS> mLevelIcons;

    /// Per-`LogLevel` pill brushes. Invalid `mPillBackground` = no
    /// pill (icon paints over the row tint).
    std::array<QBrush, LEVEL_SLOTS> mPillBackground;
    std::array<QBrush, LEVEL_SLOTS> mPillForeground;

    /// Any-level bold-or-italic flag for the `HasAnyFontStyle`
    /// fast-path. Refreshed by `BuildStyleCache`.
    bool mHasAnyFontStyle = false;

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
