#include "theme/theme_store.hpp"

#include <loglib/core/log_level.hpp>
#include <loglib/support/theme.hpp>

#include <QColor>
#include <QDebug>
#include <QFileInfo>

#include <algorithm>
#include <array>
#include <exception>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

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

using loglib::LogLevel;

constexpr std::array<LogLevel, loglib::CANONICAL_LEVEL_COUNT + 1> ALL_LEVELS = {
    LogLevel::Unknown,
    LogLevel::Trace,
    LogLevel::Debug,
    LogLevel::Info,
    LogLevel::Warn,
    LogLevel::Error,
    LogLevel::Fatal,
};

bool IsCanonicalLevelKey(const std::string &key) noexcept
{
    return std::ranges::any_of(ALL_LEVELS, [&key](LogLevel level) {
        return std::string_view(key) == loglib::CanonicalLevelName(level);
    });
}

/**
 * Warns about level keys that are not canonical, such as a typo like "Worn", so that the user can tell why an override
 * has no effect.
 */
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

/**
 * Warns once for each color that cannot be read and names its field, because the style uses the color of the palette
 * instead without saying so. An empty color means the one of the palette and gives no warning.
 */
void WarnOnUnparsableHex(const QString &source, const loglib::Theme &theme)
{
    const auto check = [&](const std::string &fieldPath, const std::optional<std::string> &hex) {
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

void WarnAboutContent(const loglib::Theme &theme, const QString &path)
{
    WarnOnUnknownLevelKeys(path, theme);
    WarnOnUnparsableHex(path, theme);
}

std::vector<ThemeStore::Entry> BuiltinThemes()
{
    constexpr std::array<const char *, 15> PATHS = {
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
    std::vector<ThemeStore::Entry> themes;
    themes.reserve(PATHS.size());
    for (const char *builtin : PATHS)
    {
        const QString path = QString::fromLatin1(builtin);
        // A program without its resources, such as some tests, has no built-in themes.
        const std::optional<std::string> content = logapp::ReadWholeFile(path);
        if (!content.has_value())
        {
            continue;
        }
        try
        {
            loglib::Theme theme = loglib::ParseTheme(*content);
            WarnAboutContent(theme, path);
            themes.push_back(
                {.entry = std::move(theme), .fromUser = false, .sourceDir = QFileInfo(path).absolutePath()}
            );
        }
        catch (const std::exception &error)
        {
            qWarning("Failed to parse built-in theme %s: %s", qUtf8Printable(path), error.what());
        }
    }
    return themes;
}

logapp::UserFileLibrary<loglib::Theme>::Format ThemeFormat()
{
    return {
        .kind = QStringLiteral("theme"),
        .parse = [](std::string_view content) { return loglib::ParseTheme(content); },
        .serialize = [](const loglib::Theme &theme) { return loglib::SerializeTheme(theme); },
        .check = WarnAboutContent,
    };
}

} // namespace

ThemeStore::ThemeStore(const QDir &folder)
    : mThemes(folder, BuiltinThemes(), ThemeFormat())
{
}

void ThemeStore::Reload()
{
    mThemes.Reload();
}

QList<ThemeStore::Listing> ThemeStore::Available() const
{
    QList<Listing> listings;
    listings.reserve(static_cast<qsizetype>(mThemes.Items().size()));
    for (const auto &[name, item] : mThemes.Items())
    {
        listings.append({.name = name, .kind = item.entry.kind, .fromUser = item.fromUser});
    }
    return listings;
}

std::optional<loglib::Theme> ThemeStore::Load(const QString &name) const
{
    const Entry *const found = mThemes.Find(name);
    return found != nullptr ? std::optional(found->entry) : std::nullopt;
}

const ThemeStore::Entry *ThemeStore::Find(const QString &name) const
{
    return mThemes.Find(name);
}

const ThemeStore::Entry *ThemeStore::First() const
{
    return mThemes.Items().empty() ? nullptr : &mThemes.Items().begin()->second;
}

QDir ThemeStore::Folder() const
{
    return mThemes.Folder();
}

bool ThemeStore::Reveal() const
{
    return logapp::RevealFolder(mThemes.Folder());
}

void ThemeStore::Save(const QString &name, loglib::Theme theme)
{
    mThemes.Save(name, std::move(theme));
}
