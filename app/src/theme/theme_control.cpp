#include "theme/theme_control.hpp"

#include "theme/color_math.hpp"

#include "settings/app_settings.hpp"
#include "theme/icon_loader.hpp"
#include "theme/log_font.hpp"

#include <loglib/config/anchor_entry.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/support/theme.hpp>

#include <QColor>
#include <QDebug>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLatin1String>
#include <QSaveFile>
#include <QString>
#include <QStringList>
#include <QTextStream>
#include <QUrl>
#include <QVariant>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace
{

constexpr char BUILTIN_LIGHT_NAME[] = "Light";
constexpr char BUILTIN_DARK_NAME[] = "Dark";

// `Light` and `Dark` are the canonical Auto-mode targets (matched
// by name in `ResolveAndApplyActive`); the rest are presets the
// user can force-select.
constexpr char BUILTIN_LIGHT_PATH[] = ":/themes/light.json";
constexpr char BUILTIN_DARK_PATH[] = ":/themes/dark.json";
constexpr char BUILTIN_GITHUB_DARK_PATH[] = ":/themes/github_dark.json";
constexpr char BUILTIN_GITHUB_LIGHT_PATH[] = ":/themes/github_light.json";
constexpr char BUILTIN_MATERIAL_DARK_PATH[] = ":/themes/material_dark.json";
constexpr char BUILTIN_MATERIAL_LIGHT_PATH[] = ":/themes/material_light.json";
constexpr char BUILTIN_MONOKAI_DARK_PATH[] = ":/themes/monokai_dark.json";
constexpr char BUILTIN_MONOKAI_LIGHT_PATH[] = ":/themes/monokai_light.json";
constexpr char BUILTIN_SOLARIZED_DARK_PATH[] = ":/themes/solarized_dark.json";
constexpr char BUILTIN_SOLARIZED_LIGHT_PATH[] = ":/themes/solarized_light.json";
constexpr char BUILTIN_NORD_PATH[] = ":/themes/nord.json";
constexpr char BUILTIN_DRACULA_PATH[] = ":/themes/dracula.json";
constexpr char BUILTIN_TOKYO_NIGHT_PATH[] = ":/themes/tokyo_night.json";
constexpr char BUILTIN_CATPPUCCIN_MOCHA_PATH[] = ":/themes/catppuccin_mocha.json";
constexpr char BUILTIN_PAPER_LIGHT_PATH[] = ":/themes/paper_light.json";

/// Read a UTF-8 text file via Qt so resource paths (`:/...`) work
/// alongside on-disk paths. Returns nullopt on open failure.
std::optional<std::string> ReadFileUtf8(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        return std::nullopt;
    }
    const QByteArray bytes = file.readAll();
    return std::string(bytes.constData(), static_cast<size_t>(bytes.size()));
}

using loglib::LogLevel;

constexpr std::array<LogLevel, loglib::CANONICAL_LEVEL_COUNT + 1> ALL_LEVELS = {
    LogLevel::Unknown,
    LogLevel::Trace,
    LogLevel::Debug,
    LogLevel::Info,
    LogLevel::Warn,
    LogLevel::Error,
    LogLevel::Fatal
};

bool IsCanonicalLevelKey(const std::string &key) noexcept
{
    return std::ranges::any_of(ALL_LEVELS, [&key](LogLevel level) {
        return std::string_view(key) == loglib::CanonicalLevelName(level);
    });
}

/// Warn about non-canonical level keys (e.g. typos like `"Worn"`)
/// so users can tell their override was ignored. Walks
/// `theme.levels`, `theme.levelsHighContrast`, and
/// `levelColumnOverride.levels` so typos surface from any of them.
void WarnOnUnknownLevelKeys(const QString &source, const loglib::Theme &theme)
{
    for (const auto &[key, value] : theme.levels)
    {
        if (!IsCanonicalLevelKey(key))
        {
            qWarning(
                "Theme %s has unrecognised level key `%s`; expected one of "
                "Trace/Debug/Info/Warn/Error/Fatal/Unknown. The entry is ignored.",
                qUtf8Printable(source),
                key.c_str()
            );
        }
    }
    for (const auto &[key, value] : theme.levelsHighContrast)
    {
        if (!IsCanonicalLevelKey(key))
        {
            qWarning(
                "Theme %s has unrecognised levelsHighContrast key `%s`; expected "
                "one of Trace/Debug/Info/Warn/Error/Fatal/Unknown. The entry is ignored.",
                qUtf8Printable(source),
                key.c_str()
            );
        }
    }
    if (theme.levelColumnOverride.has_value())
    {
        for (const auto &[key, ignored] : theme.levelColumnOverride->levels)
        {
            if (!IsCanonicalLevelKey(key))
            {
                qWarning(
                    "Theme %s has unrecognised levelColumnOverride.levels key `%s`; "
                    "expected one of Trace/Debug/Info/Warn/Error/Fatal/Unknown. "
                    "The entry is ignored.",
                    qUtf8Printable(source),
                    key.c_str()
                );
            }
        }
    }
}

/// Emit one `qWarning` per unparsable hex in @p theme, naming the
/// field (`chrome.toolTipBase`, `levels.Warn.foreground`, ...).
/// Called once at theme-discovery time so the silent fallback in
/// `BrushFromHex` doesn't spam on every cache rebuild. Empty /
/// nullopt values are "use palette default" and never warn.
void WarnOnUnparsableHex(const QString &source, const loglib::Theme &theme)
{
    auto check = [&](const std::string &fieldPath, const std::optional<std::string> &hex) {
        if (!hex.has_value() || hex->empty())
        {
            return;
        }
        const QString hexQ = QString::fromStdString(*hex);
        if (QColor(hexQ).isValid())
        {
            return;
        }
        qWarning(
            "Theme %s field `%s` has hex `%s` that did not parse; using palette default.",
            qUtf8Printable(source),
            fieldPath.c_str(),
            qUtf8Printable(hexQ)
        );
    };

    for (const auto &[key, style] : theme.levels)
    {
        const std::string base = "levels." + key + ".";
        check(base + "foreground", style.foreground);
        check(base + "background", style.background);
        check(base + "chart", style.chart);
    }
    for (const auto &[key, style] : theme.levelsHighContrast)
    {
        const std::string base = "levelsHighContrast." + key + ".";
        check(base + "foreground", style.foreground);
        check(base + "background", style.background);
        check(base + "chart", style.chart);
    }
    check("table.background", theme.table.background);
    check("table.alternateRowBackground", theme.table.alternateRowBackground);
    check("table.selectionBackground", theme.table.selectionBackground);
    check("table.selectionForeground", theme.table.selectionForeground);
    check("table.headerBackground", theme.table.headerBackground);
    check("table.headerForeground", theme.table.headerForeground);
    check("chrome.window", theme.chrome.window);
    check("chrome.windowText", theme.chrome.windowText);
    check("chrome.text", theme.chrome.text);
    check("chrome.button", theme.chrome.button);
    check("chrome.buttonText", theme.chrome.buttonText);
    check("chrome.placeholderText", theme.chrome.placeholderText);
    check("chrome.toolTipBase", theme.chrome.toolTipBase);
    check("chrome.toolTipText", theme.chrome.toolTipText);
    for (size_t i = 0; i < theme.anchorPalette.size(); ++i)
    {
        check("anchorPalette[" + std::to_string(i) + "]", std::optional<std::string>(theme.anchorPalette[i]));
    }
    for (size_t i = 0; i < theme.highlightPalette.size(); ++i)
    {
        const auto &slot = theme.highlightPalette[i];
        const std::string base = "highlightPalette[" + std::to_string(i) + "].";
        check(base + "background", slot.background);
        check(base + "foreground", slot.foreground);
    }
    if (theme.levelColumnOverride.has_value())
    {
        for (const auto &[key, levelOverride] : theme.levelColumnOverride->levels)
        {
            const std::string base = "levelColumnOverride.levels." + key + ".";
            check(base + "pillBackground", levelOverride.pillBackground);
            check(base + "pillForeground", levelOverride.pillForeground);
        }
    }
}

bool IsReservedWin32DeviceName(const QString &name)
{
    // Win32 reserves these names (with or without an extension);
    // opening one yields a device handle instead of a file.
    static constexpr std::array<const char *, 22> RESERVED = {"CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2",
                                                              "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
                                                              "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5",
                                                              "LPT6", "LPT7", "LPT8", "LPT9"};
    const QString upper = name.toUpper();
    return std::ranges::any_of(RESERVED, [&upper](const char *reserved) {
        return upper == QString::fromLatin1(reserved);
    });
}

std::optional<loglib::Theme> ParseFileToTheme(const QString &path)
{
    const auto bytes = ReadFileUtf8(path);
    if (!bytes.has_value())
    {
        return std::nullopt;
    }
    try
    {
        return loglib::ParseTheme(*bytes);
    }
    catch (const std::exception &)
    {
        // Swallow parse errors at scan time so one broken file
        // cannot wedge the app on startup.
        return std::nullopt;
    }
}

/** An empty name counts as none. */
bool NamesFontFamily(const loglib::Theme &theme)
{
    return !log_font::FamilyOf(theme).isEmpty();
}

/** A size that cannot be used counts as none. */
bool NamesFontSize(const loglib::Theme &theme)
{
    return theme.app.fontSize.value_or(0) > 0;
}

} // namespace

ThemeControl::ThemeControl(
    const AppSettings &settings,
    QDir themesFolder,
    const QFont &desktopFont,
    std::unique_ptr<SystemColorScheme> systemColorScheme,
    QObject *parent
)
    : QObject(parent),
      mSettings(settings),
      mThemesFolder(std::move(themesFolder)),
      mHighContrast(settings.HighContrastLevels()),
      mDesktopFont(desktopFont),
      mSystemColorScheme(std::move(systemColorScheme))
{
    LoadConfiguration();
    // The log font may be the same as before, and then nothing has applied the saved zoom yet.
    UpdateTableFont();
    connect(&mSettings, &AppSettings::themeChanged, this, &ThemeControl::SetActiveSelection);
    connect(&mSettings, &AppSettings::highContrastLevelsChanged, this, &ThemeControl::SetHighContrast);
    connect(&mSettings, &AppSettings::logFontChanged, this, &ThemeControl::UpdateLogFont);
    connect(&mSettings, &AppSettings::tableZoomChanged, this, &ThemeControl::UpdateTableFont);
}

void ThemeControl::Reevaluate()
{
    // A theme that the user chose stays, whatever the desktop does.
    if (!mActiveSelection.isEmpty())
    {
        return;
    }
    ResolveAndApplyActive(/*emitWhenUnchanged=*/false);
}

void ThemeControl::ReloadAll()
{
    DiscoverThemes();
    // The chosen theme may be back after it was missing.
    mActiveSelection = mSettings.Theme();
    ResolveAndApplyActive(/*emitWhenUnchanged=*/true);
}

const loglib::Theme &ThemeControl::Active() const
{
    return mActive;
}

const ThemeStyle &ThemeControl::Style() const
{
    if (!mStyle.has_value())
    {
        mStyle = BuildThemeStyle(mActive, mHighContrast, mActiveSourceDir, mActiveFromUser);
    }
    return *mStyle;
}

const QFont &ThemeControl::LogFont() const noexcept
{
    return mLogFont;
}

QFont ThemeControl::ApplicationFont() const
{
    QFont font = mDesktopFont;
    if (NamesFontFamily(mActive))
    {
        font.setFamily(log_font::FamilyOf(mActive));
    }
    if (NamesFontSize(mActive))
    {
        font.setPointSize(*mActive.app.fontSize);
    }
    return font;
}

void ThemeControl::SetDesktopFont(const QFont &font)
{
    if (font == mDesktopFont)
    {
        return;
    }
    mDesktopFont = font;
    UpdateLogFont();
}

void ThemeControl::UpdateLogFont()
{
    if (TakeLogFont())
    {
        emit logFontChanged();
        UpdateTableFont();
    }
}

bool ThemeControl::TakeLogFont()
{
    const QFont font = log_font::Resolve(mSettings.LogFont(), mActive, ApplicationFont());
    if (font == mLogFont)
    {
        return false;
    }
    mLogFont = font;
    return true;
}

const QFont &ThemeControl::TableFont() const noexcept
{
    return mTableFont;
}

qreal ThemeControl::TableZoom() const noexcept
{
    return mTableZoom;
}

void ThemeControl::UpdateTableFont()
{
    if (TakeTableFont())
    {
        emit tableFontChanged();
    }
}

bool ThemeControl::TakeTableFont()
{
    constexpr qreal PERCENT = 100.0;
    mTableZoom = mSettings.TableZoom() / PERCENT;
    QFont font = mLogFont;
    // A font has its size in points or in pixels, and gives a negative value for the other one.
    if (font.pointSizeF() > 0)
    {
        font.setPointSizeF(font.pointSizeF() * mTableZoom);
    }
    else
    {
        font.setPixelSize(std::max(1, qRound(font.pixelSize() * mTableZoom)));
    }
    if (font == mTableFont)
    {
        return false;
    }
    mTableFont = std::move(font);
    return true;
}

void ThemeControl::SetHighContrast(bool on)
{
    if (mHighContrast == on)
    {
        return;
    }
    mHighContrast = on;
    // Without strong colors in the theme, nothing looks different, and the next theme picks the preference up.
    if (mActive.levelsHighContrast.empty())
    {
        return;
    }
    mStyle.reset();
    emit themeChanged();
}

QString ThemeControl::ActiveSelection() const
{
    return mActiveSelection;
}

void ThemeControl::SetActiveSelection(const QString &nameOrAuto)
{
    if (nameOrAuto == mActiveSelection)
    {
        return;
    }
    mActiveSelection = nameOrAuto;
    ResolveAndApplyActive(/*emitWhenUnchanged=*/false);
}

QList<ThemeControl::ThemeListing> ThemeControl::AvailableThemes() const
{
    QList<ThemeListing> out;
    out.reserve(static_cast<int>(mIndex.size()));
    for (const auto &[name, entry] : mIndex)
    {
        out.append(ThemeListing{.name = name, .kind = entry.theme.kind, .fromUser = entry.fromUser});
    }
    return out;
}

std::optional<loglib::Theme> ThemeControl::Load(const QString &name) const
{
    const auto it = mIndex.find(name);
    if (it == mIndex.end())
    {
        return std::nullopt;
    }
    return it->second.theme;
}

QDir ThemeControl::UserThemesDir() const
{
    if (!mThemesFolder.exists())
    {
        mThemesFolder.mkpath(QStringLiteral("."));
    }
    return mThemesFolder;
}

bool ThemeControl::RevealUserThemesDir() const
{
    const QDir dir = UserThemesDir();
    if (!dir.exists())
    {
        return false;
    }
    return QDesktopServices::openUrl(QUrl::fromLocalFile(dir.absolutePath()));
}

QString ThemeControl::SanitiseThemeName(const QString &name)
{
    if (name.isEmpty())
    {
        throw std::runtime_error("Theme name must not be empty");
    }
    if (name != name.trimmed())
    {
        throw std::runtime_error("Theme name must not have leading or trailing whitespace");
    }
    if (name == QStringLiteral(".") || name == QStringLiteral(".."))
    {
        throw std::runtime_error(R"(Theme name must not be "." or "..")");
    }
    if (name.contains(QStringLiteral("..")))
    {
        throw std::runtime_error("Theme name must not contain \"..\"");
    }
    // Reject path separators, invalid-on-some-platform filename
    // characters, and ASCII control bytes.
    constexpr char16_t FIRST_PRINTABLE_ASCII = 0x20U;
    for (const QChar ch : name)
    {
        if (ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QLatin1Char(':') || ch == QLatin1Char('<') ||
            ch == QLatin1Char('>') || ch == QLatin1Char('"') || ch == QLatin1Char('|') || ch == QLatin1Char('?') ||
            ch == QLatin1Char('*') || ch.unicode() < FIRST_PRINTABLE_ASCII)
        {
            throw std::runtime_error("Theme name contains invalid character");
        }
    }
    if (IsReservedWin32DeviceName(name))
    {
        throw std::runtime_error("Theme name matches a reserved Win32 device name");
    }
    // Win32 strips trailing `.` / ` ` on create, which would let
    // "Dark." silently shadow the built-in "Dark".
    if (name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' ')))
    {
        throw std::runtime_error("Theme name must not end with a dot or space");
    }
    return name;
}

void ThemeControl::SaveUserTheme(const QString &name, loglib::Theme theme)
{
    const QString sanitised = SanitiseThemeName(name);

    // Pin on-disk `name` so the index key matches even after the
    // file is renamed on disk.
    theme.name = sanitised.toStdString();
    const std::string json = loglib::SerializeTheme(theme);

    const QDir dir = UserThemesDir();
    const QString path = dir.filePath(sanitised + QStringLiteral(".json"));

    // `QSaveFile` writes atomically (temp file + rename on commit)
    // and handles UTF-8 paths on Windows, unlike `std::ofstream`.
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        throw std::runtime_error(
            "Failed to open user theme file: " + path.toStdString() + " (" + file.errorString().toStdString() + ")"
        );
    }
    const QByteArray bytes = QByteArray::fromStdString(json);
    if (file.write(bytes) != bytes.size())
    {
        throw std::runtime_error(
            "Failed to write user theme file: " + path.toStdString() + " (" + file.errorString().toStdString() + ")"
        );
    }
    if (!file.commit())
    {
        throw std::runtime_error(
            "Failed to commit user theme file: " + path.toStdString() + " (" + file.errorString().toStdString() + ")"
        );
    }

    // Refresh the index so the new entry is immediately visible.
    DiscoverThemes();

    // If the saved theme is the active one, re-resolve so the
    // new bytes propagate via `themeChanged`. Unrelated themes
    // skip the re-apply through the byte-equal fast-path in
    // `ResolveAndApplyActive`.
    if (sanitised == mActiveName)
    {
        ResolveAndApplyActive(/*emitWhenUnchanged=*/true);
    }
}

void ThemeControl::LoadConfiguration()
{
    DiscoverThemes();
    mActiveSelection = mSettings.Theme();
    ResolveAndApplyActive(/*emitWhenUnchanged=*/false);
}

void ThemeControl::DiscoverThemes()
{
    mIndex.clear();

    // Shared ingest path. Empty `name` falls back to the file
    // basename (warns); user-dir collisions keep the first hit and
    // warn so the silent overwrite doesn't go unnoticed.
    auto ingest = [&](const QString &path, bool fromUser) {
        auto theme = ParseFileToTheme(path);
        if (!theme.has_value())
        {
            return;
        }
        QString name = QString::fromStdString(theme->name);
        if (name.isEmpty())
        {
            name = QFileInfo(path).completeBaseName();
            qWarning(
                "%s theme %s has no `name` field; using file basename %s. Add a "
                "`name` entry to suppress this warning.",
                fromUser ? "User" : "Built-in",
                qUtf8Printable(path),
                qUtf8Printable(name)
            );
            theme->name = name.toStdString();
        }
        if (fromUser)
        {
            if (const auto existing = mIndex.find(name); existing != mIndex.end() && existing->second.fromUser)
            {
                qWarning(
                    "User theme name %s is already taken by a previously-loaded file; the "
                    "second file %s is ignored. Rename one of the two `name` entries to "
                    "make both discoverable.",
                    qUtf8Printable(name),
                    qUtf8Printable(path)
                );
                return;
            }
        }
        WarnOnUnknownLevelKeys(path, *theme);
        WarnOnUnparsableHex(path, *theme);
        // `QFileInfo::absolutePath()` works for qrc and on-disk
        // paths alike; `BuildStyleCache` uses it to resolve
        // relative icon paths.
        const QString sourceDir = QFileInfo(path).absolutePath();
        mIndex[name] = IndexEntry{.theme = std::move(*theme), .fromUser = fromUser, .sourceDir = sourceDir};
    };

    // Built-ins first, so a same-named user file overrides them.
    constexpr std::array<const char *, 15> BUILTIN_PATHS = {
        BUILTIN_LIGHT_PATH,
        BUILTIN_DARK_PATH,
        BUILTIN_GITHUB_DARK_PATH,
        BUILTIN_GITHUB_LIGHT_PATH,
        BUILTIN_MATERIAL_DARK_PATH,
        BUILTIN_MATERIAL_LIGHT_PATH,
        BUILTIN_MONOKAI_DARK_PATH,
        BUILTIN_MONOKAI_LIGHT_PATH,
        BUILTIN_SOLARIZED_DARK_PATH,
        BUILTIN_SOLARIZED_LIGHT_PATH,
        BUILTIN_NORD_PATH,
        BUILTIN_DRACULA_PATH,
        BUILTIN_TOKYO_NIGHT_PATH,
        BUILTIN_CATPPUCCIN_MOCHA_PATH,
        BUILTIN_PAPER_LIGHT_PATH,
    };
    for (const char *path : BUILTIN_PATHS)
    {
        ingest(QString::fromLatin1(path), /*fromUser=*/false);
    }

    // User entries shadow built-ins. Sort alphabetically so the
    // tie-breaker for `name` collisions is deterministic across
    // platforms.
    const QDir userDir = UserThemesDir();
    const QStringList userFiles = userDir.entryList(QStringList{QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (const QString &file : userFiles)
    {
        ingest(userDir.filePath(file), /*fromUser=*/true);
    }
}

void ThemeControl::ResolveAndApplyActive(bool emitWhenUnchanged)
{
    loglib::Theme chosen;
    QString chosenSourceDir;
    bool chosenFromUser = false;
    bool found = false;

    if (!mActiveSelection.isEmpty())
    {
        if (const auto it = mIndex.find(mActiveSelection); it != mIndex.end())
        {
            chosen = it->second.theme;
            chosenSourceDir = it->second.sourceDir;
            chosenFromUser = it->second.fromUser;
            found = true;
        }
        else
        {
            // Stale selection (theme deleted, settings copied
            // across machines, etc.): coerce in-memory state to
            // Auto. The preference stays, because only the user
            // changes it.
            qInfo("Theme selection %s no longer exists; reverting to Auto.", qUtf8Printable(mActiveSelection));
            mActiveSelection.clear();
        }
    }
    if (!found)
    {
        // Auto: pick by the scheme of the desktop. Release a pin of
        // the previous theme first, because it hides that scheme.
        mSystemColorScheme->Release();
        const bool osDark = (mSystemColorScheme->Current() == Qt::ColorScheme::Dark);
        const QString desiredName =
            osDark ? QString::fromLatin1(BUILTIN_DARK_NAME) : QString::fromLatin1(BUILTIN_LIGHT_NAME);
        if (const auto it = mIndex.find(desiredName); it != mIndex.end())
        {
            chosen = it->second.theme;
            chosenSourceDir = it->second.sourceDir;
            chosenFromUser = it->second.fromUser;
            found = true;
        }
    }
    if (!found && !mIndex.empty())
    {
        // Last resort -- keep the app usable in a broken install.
        chosen = mIndex.begin()->second.theme;
        chosenSourceDir = mIndex.begin()->second.sourceDir;
        chosenFromUser = mIndex.begin()->second.fromUser;
        found = true;
    }
    if (!found)
    {
        return;
    }

    const QString newName = QString::fromStdString(chosen.name);
    const bool unchanged = (newName == mActiveName);

    // A Force<->Auto flip with the same resolved name still needs
    // `ApplyColorSchemeHint` to pin or release the scheme of the desktop.
    const bool selectionModeChanged = mActiveSelection.isEmpty() != mAppliedSelection.isEmpty();

    // A theme of the same name is not announced again.
    if (unchanged && !emitWhenUnchanged)
    {
        if (selectionModeChanged)
        {
            // Only the colour-scheme hint needs updating; palette
            // and caches are still valid.
            ApplyColorSchemeHint(mActive);
            mAppliedSelection = mActiveSelection;
        }
        return;
    }

    // ReloadAll fast-path: byte-equal theme means nothing to do.
    if (unchanged && emitWhenUnchanged && chosen == mActive && !selectionModeChanged)
    {
        return;
    }

    mActive = std::move(chosen);
    mActiveName = newName;
    mActiveSourceDir = chosenSourceDir;
    mActiveFromUser = chosenFromUser;
    mAppliedSelection = mActiveSelection;
    // Built again when something asks for it.
    mStyle.reset();
    // Whoever applies the theme needs the scheme of the desktop to be set, and the fonts have to be right by then.
    ApplyColorSchemeHint(mActive);
    const bool logFontIsNew = TakeLogFont();
    const bool tableFontIsNew = TakeTableFont();
    emit themeChanged();
    // The widgets take the fonts after the application has the look of the theme.
    if (logFontIsNew)
    {
        emit logFontChanged();
    }
    if (tableFontIsNew)
    {
        emit tableFontChanged();
    }
}

void ThemeControl::ApplyColorSchemeHint(const loglib::Theme &theme)
{
    // Auto mode leaves the scheme unset, so that Qt tracks the
    // desktop and reports when it changes.
    if (mActiveSelection.isEmpty())
    {
        mSystemColorScheme->Release();
        return;
    }
    mSystemColorScheme->Pin(theme.kind == loglib::ThemeKind::Dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
}
