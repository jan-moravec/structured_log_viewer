#include "theme/theme_style.hpp"

#include "settings/app_settings.hpp"
#include "theme/color_math.hpp"
#include "theme/icon_loader.hpp"
#include "theme/theme_palette.hpp"

#include <loglib/support/theme.hpp>

#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QLatin1String>
#include <QPalette>
#include <QStyle>

#include <algorithm>
#include <string>
#include <string_view>

namespace
{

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

/**
 * The colors of anchors that a theme leaves out, eight different hues that can be read on light and on dark themes.
 */
constexpr std::array<const char *, loglib::ANCHOR_PALETTE_SIZE> ANCHOR_FALLBACK_PALETTE = {
    "#B91C1C",
    "#C2410C",
    "#A16207",
    "#15803D",
    "#0F766E",
    "#0369A1",
    "#7E22CE",
    "#BE185D",
};

/**
 * The backgrounds of highlight rules that a theme leaves out, sixteen different hues. BuildHighlights adds a readable
 * text color.
 */
constexpr std::array<const char *, loglib::HIGHLIGHT_PALETTE_SIZE> HIGHLIGHT_FALLBACK_BACKGROUND_PALETTE = {
    "#FCA5A5", // red-300
    "#FDBA74", // orange-300
    "#FCD34D", // amber-300
    "#FDE047", // yellow-300
    "#BEF264", // lime-300
    "#86EFAC", // green-300
    "#6EE7B7", // emerald-300
    "#5EEAD4", // teal-300
    "#7DD3FC", // sky-300
    "#93C5FD", // blue-300
    "#A5B4FC", // indigo-300
    "#C4B5FD", // violet-300
    "#D8B4FE", // purple-300
    "#F0ABFC", // fuchsia-300
    "#F9A8D4", // pink-300
    "#D1D5DB", // gray-300 (neutral)
};

std::size_t LevelIndex(LogLevel level) noexcept
{
    return static_cast<std::size_t>(level);
}

/** A color that is missing or does not parse gives an invalid one. ThemeControl warns about the second case. */
QColor ColorFromHex(const std::optional<std::string> &hex)
{
    return hex.has_value() && !hex->empty() ? QColor(QString::fromStdString(*hex)) : QColor();
}

/** A brush without a color stands for the usual color of the palette. */
QBrush BrushFromHex(const std::optional<std::string> &hex)
{
    const QColor color = ColorFromHex(hex);
    return color.isValid() ? QBrush{color} : QBrush{};
}

/** Mixes the muted text into the surface. The share is that of the muted text. */
QColor Pale(const QPalette &palette, float share)
{
    const QColor muted = palette.color(QPalette::PlaceholderText);
    const QColor surface = palette.color(QPalette::Base);
    const float rest = std::clamp(1.0F - share, 0.0F, 1.0F);
    return QColor::fromRgbF(
        (muted.redF() * (1.0F - rest)) + (surface.redF() * rest),
        (muted.greenF() * (1.0F - rest)) + (surface.greenF() * rest),
        (muted.blueF() * (1.0F - rest)) + (surface.blueF() * rest),
        1.0F
    );
}

/** The color of a level in charts. The theme can leave out any color, also the one of the text. */
QColor ChartColor(const loglib::LevelStyle &style, LogLevel level, const QPalette &palette)
{
    if (const QColor own = ColorFromHex(style.chart); own.isValid())
    {
        return own;
    }
    const QColor surface = palette.color(QPalette::Base);
    const auto strong = [&](const QColor &usual) {
        const QColor text = ColorFromHex(style.foreground);
        return logapp::WithContrast(text.isValid() ? text : usual, surface, logapp::SHAPE_CONTRAST);
    };
    // How much of the muted text goes into the color. The rest is the background.
    constexpr float INFO_SHARE = 0.6F;
    constexpr float QUIET_SHARE = 0.45F;
    switch (level)
    {
    case LogLevel::Fatal:
    case LogLevel::Error:
        return strong(QColor(logapp::ErrorTextColorHex(surface)));
    case LogLevel::Warn:
        return strong(QColor(QStringLiteral("#D97706")));
    case LogLevel::Info:
        return Pale(palette, INFO_SHARE);
    case LogLevel::Debug:
    case LogLevel::Trace:
    case LogLevel::Unknown:
        break;
    }
    return Pale(palette, QUIET_SHARE);
}

/**
 * Returns the path of an icon that a theme names, or an empty one with a warning if it must not be used.
 *
 * Resource paths are fine for every theme. An absolute path is fine only for a theme of the user. A relative path is
 * one beside the theme file, and in a theme of the user it must not climb out of that folder, so that a shared theme
 * cannot reach other files.
 */
QString ResolveIconPath(const std::string &named, const QString &sourceDir, bool fromUser)
{
    QString path = QString::fromStdString(named);
    if (path.isEmpty())
    {
        return {};
    }
    if (path.startsWith(QLatin1String(":/")))
    {
        return path;
    }
    if (QFileInfo(path).isAbsolute())
    {
        if (!fromUser)
        {
            qWarning(
                "Built-in theme references absolute icon path %s; expected a `:/...` "
                "resource path. Icon ignored.",
                qUtf8Printable(path)
            );
            return {};
        }
        return path;
    }
    if (fromUser)
    {
        // Cleaning removes "./" and "..", so what is left of them leads outside.
        const QString cleaned = QDir::cleanPath(path);
        if (cleaned.startsWith(QStringLiteral("../")) || cleaned == QStringLiteral("..") ||
            cleaned.contains(QStringLiteral("/../")))
        {
            qWarning("User theme icon path %s uses parent-directory traversal; icon ignored.", qUtf8Printable(path));
            return {};
        }
    }
    if (sourceDir.isEmpty())
    {
        return path;
    }
    return QDir(sourceDir).filePath(path);
}

/** The size of small icons of the application style. */
int SmallIconSize()
{
    constexpr int FALLBACK_ICON_SIZE_PX = 16;
    const QStyle *style = QApplication::style();
    const int metric = style != nullptr ? style->pixelMetric(QStyle::PM_SmallIconSize) : 0;
    return metric > 0 ? metric : FALLBACK_ICON_SIZE_PX;
}

/** An icon that stays sharp in a table that the user zoomed in. */
QIcon LevelIcon(const QString &path, const QColor &color, int sizePx, qreal dpr)
{
    QIcon icon = icon_loader::MakeThemedIcon(path, color, sizePx, dpr);
    constexpr int LARGEST_ZOOM = AppSettings::HIGHEST_TABLE_ZOOM / 100;
    const int largePx = sizePx * LARGEST_ZOOM;
    const QIcon large = icon_loader::MakeThemedIcon(path, color, largePx, dpr);
    icon.addPixmap(large.pixmap(QSize(largePx, largePx), dpr));
    return icon;
}

} // namespace

ThemeStyle BuildThemeStyle(const loglib::Theme &theme, bool highContrast, const QString &sourceDir, bool fromUser)
{
    // A theme sets every color that rows, charts and icons need, so the palette of the style does not matter here.
    const QPalette palette = ThemePalette(theme, QPalette());
    ThemeStyle style;
    style.BuildLevels(theme, highContrast, palette);
    style.BuildAnchors(theme);
    style.BuildHighlights(theme);
    style.BuildLevelColumn(theme, palette, sourceDir, fromUser);
    return style;
}

void ThemeStyle::BuildLevels(const loglib::Theme &theme, bool highContrast, const QPalette &palette)
{
    mHasLevelsHighContrast = !theme.levelsHighContrast.empty();
    for (const LogLevel level : ALL_LEVELS)
    {
        const loglib::LevelStyle style = loglib::StyleForLevel(theme, level, highContrast);
        const std::size_t index = LevelIndex(level);
        mForeground[index] = BrushFromHex(style.foreground);
        mBackground[index] = BrushFromHex(style.background);
        mChartColors[index] = ChartColor(style, level, palette);
        mFonts[index] = QFont();
        if (style.bold)
        {
            mFonts[index].setBold(true);
        }
        if (style.italic)
        {
            mFonts[index].setItalic(true);
        }
        mHasFontStyle[index] = style.bold || style.italic;
        mHasAnyFontStyle = mHasAnyFontStyle || mHasFontStyle[index];
    }
}

void ThemeStyle::BuildAnchors(const loglib::Theme &theme)
{
    for (std::size_t slot = 0; slot < loglib::ANCHOR_PALETTE_SIZE; ++slot)
    {
        QColor background;
        if (slot < theme.anchorPalette.size() && !theme.anchorPalette[slot].empty())
        {
            background = QColor(QString::fromStdString(theme.anchorPalette[slot]));
        }
        if (!background.isValid())
        {
            background = QColor(QString::fromLatin1(ANCHOR_FALLBACK_PALETTE[slot]));
        }
        mAnchorBackground[slot] = QBrush{background};
        mAnchorForeground[slot] = QBrush{logapp::ReadableTextOn(background)};
    }
}

void ThemeStyle::BuildHighlights(const loglib::Theme &theme)
{
    // A slot can lack either color. A missing text color is the readable one, as for anchors.
    for (std::size_t slot = 0; slot < loglib::HIGHLIGHT_PALETTE_SIZE; ++slot)
    {
        QColor background;
        QColor foreground;
        if (slot < theme.highlightPalette.size())
        {
            const loglib::HighlightSlot &themeSlot = theme.highlightPalette[slot];
            background = ColorFromHex(themeSlot.background);
            foreground = ColorFromHex(themeSlot.foreground);
        }
        if (!background.isValid())
        {
            background = QColor(QString::fromLatin1(HIGHLIGHT_FALLBACK_BACKGROUND_PALETTE[slot]));
        }
        if (!foreground.isValid())
        {
            foreground = logapp::ReadableTextOn(background);
        }
        mHighlightBackground[slot] = QBrush{background};
        mHighlightForeground[slot] = QBrush{foreground};
    }
}

void ThemeStyle::BuildLevelColumn(
    const loglib::Theme &theme, const QPalette &palette, const QString &sourceDir, bool fromUser
)
{
    if (!theme.levelColumnOverride.has_value())
    {
        return;
    }
    mHasLevelColumnOverride = true;
    const loglib::LevelColumnOverride &override = *theme.levelColumnOverride;

    // No value, an empty text and a text mean different things to the header.
    if (override.header.has_value())
    {
        mLevelColumnHeaderText = QString::fromStdString(*override.header);
    }

    // The delegate scales the icons down to fit the pill.
    const int sizePx = SmallIconSize();
    const qreal dpr = qApp->devicePixelRatio();
    const QColor windowText = palette.color(QPalette::Active, QPalette::WindowText);

    if (override.headerIcon.has_value() && !override.headerIcon->empty())
    {
        const QString path = ResolveIconPath(*override.headerIcon, sourceDir, fromUser);
        if (!path.isEmpty())
        {
            mLevelColumnHeaderIcon = icon_loader::MakeThemedIcon(path, windowText, sizePx, dpr);
        }
    }

    for (const LogLevel level : ALL_LEVELS)
    {
        const auto entry = std::ranges::find_if(override.levels, [level](const auto &candidate) {
            return std::string_view(candidate.first) == loglib::CanonicalLevelName(level);
        });
        if (entry == override.levels.end())
        {
            continue;
        }
        const loglib::LevelDisplayOverride &display = entry->second;
        const std::size_t index = LevelIndex(level);
        mPillBackground[index] = BrushFromHex(display.pillBackground);

        QColor color = ColorFromHex(display.pillForeground);
        if (!color.isValid() && mForeground[index].style() != Qt::NoBrush)
        {
            color = mForeground[index].color();
        }
        if (!color.isValid())
        {
            color = windowText;
        }
        mPillForeground[index] = QBrush{color};

        if (display.icon.has_value() && !display.icon->empty())
        {
            const QString path = ResolveIconPath(*display.icon, sourceDir, fromUser);
            if (!path.isEmpty())
            {
                mLevelIcons[index] = LevelIcon(path, color, sizePx, dpr);
            }
        }
    }
}

QBrush ThemeStyle::ForegroundFor(loglib::LogLevel level) const noexcept
{
    const std::size_t index = LevelIndex(level);
    return index < LEVEL_SLOTS ? mForeground[index] : QBrush();
}

QBrush ThemeStyle::BackgroundFor(loglib::LogLevel level) const noexcept
{
    const std::size_t index = LevelIndex(level);
    return index < LEVEL_SLOTS ? mBackground[index] : QBrush();
}

QColor ThemeStyle::ChartColorFor(loglib::LogLevel level) const noexcept
{
    const std::size_t index = LevelIndex(level);
    return index < LEVEL_SLOTS ? mChartColors[index] : QColor();
}

QFont ThemeStyle::FontFor(loglib::LogLevel level) const noexcept
{
    const std::size_t index = LevelIndex(level);
    return index < LEVEL_SLOTS ? mFonts[index] : QFont();
}

bool ThemeStyle::HasFontStyle(loglib::LogLevel level) const noexcept
{
    const std::size_t index = LevelIndex(level);
    return index < LEVEL_SLOTS && mHasFontStyle[index];
}

bool ThemeStyle::HasAnyFontStyle() const noexcept
{
    return mHasAnyFontStyle;
}

QBrush ThemeStyle::AnchorBrushFor(std::uint8_t colorIndex, int role) const noexcept
{
    if (colorIndex >= loglib::ANCHOR_PALETTE_SIZE)
    {
        return {};
    }
    switch (role)
    {
    case Qt::BackgroundRole:
        return mAnchorBackground[colorIndex];
    case Qt::ForegroundRole:
        return mAnchorForeground[colorIndex];
    default:
        return {};
    }
}

QBrush ThemeStyle::HighlightBrushFor(std::uint8_t slotIndex, int role) const noexcept
{
    if (slotIndex == 0 || slotIndex > loglib::HIGHLIGHT_PALETTE_SIZE)
    {
        return {};
    }
    const std::size_t index = static_cast<std::size_t>(slotIndex) - 1;
    switch (role)
    {
    case Qt::BackgroundRole:
        return mHighlightBackground[index];
    case Qt::ForegroundRole:
        return mHighlightForeground[index];
    default:
        return {};
    }
}

bool ThemeStyle::HasLevelColumnOverride() const noexcept
{
    return mHasLevelColumnOverride;
}

bool ThemeStyle::HasLevelsHighContrast() const noexcept
{
    return mHasLevelsHighContrast;
}

QIcon ThemeStyle::IconFor(loglib::LogLevel level) const noexcept
{
    const std::size_t index = LevelIndex(level);
    return index < LEVEL_SLOTS ? mLevelIcons[index] : QIcon();
}

QBrush ThemeStyle::PillBackgroundFor(loglib::LogLevel level) const noexcept
{
    const std::size_t index = LevelIndex(level);
    return index < LEVEL_SLOTS ? mPillBackground[index] : QBrush();
}

QBrush ThemeStyle::PillForegroundFor(loglib::LogLevel level) const noexcept
{
    const std::size_t index = LevelIndex(level);
    return index < LEVEL_SLOTS ? mPillForeground[index] : QBrush();
}

std::optional<QString> ThemeStyle::LevelColumnHeaderTextOverride() const
{
    return mLevelColumnHeaderText;
}

QIcon ThemeStyle::LevelColumnHeaderIcon() const
{
    return mLevelColumnHeaderIcon;
}
