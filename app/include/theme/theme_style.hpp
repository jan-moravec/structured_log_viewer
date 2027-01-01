/**
 * @brief Everything that rows, charts and the level column take from one theme.
 *
 * A theme file has colors as text and names of icons. BuildThemeStyle turns them into brushes, fonts and icons once,
 * so that painting only reads them. ThemeControl keeps the style of the active theme.
 */
#pragma once

#include <loglib/config/anchor_entry.hpp>
#include <loglib/config/highlight_rule.hpp>
#include <loglib/core/log_level.hpp>

#include <QBrush>
#include <QColor>
#include <QFont>
#include <QIcon>
#include <QString>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace loglib
{
struct Theme;
} // namespace loglib
class QPalette;

namespace logapp
{

/** @brief The brushes, fonts and icons of a theme. It does not change after it is built. */
class ThemeStyle
{
public:
    /** @brief Returns the text color of a level, or a brush without a color for the usual one. */
    [[nodiscard]] QBrush ForegroundFor(loglib::LogLevel level) const noexcept;

    /** @brief Returns the row color of a level, or a brush without a color for the usual one. */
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

    /** @brief Whether the theme sets bold or italic for this level. */
    [[nodiscard]] bool HasFontStyle(loglib::LogLevel level) const noexcept;

    /** @brief Whether the theme sets bold or italic for any level. */
    [[nodiscard]] bool HasAnyFontStyle() const noexcept;

    /**
     * @brief Returns the row color of an anchor for the background role, and black or white for the foreground role.
     *
     * Any other role and a color that does not exist give a brush without a color, so that the caller goes on with its
     * usual colors.
     */
    [[nodiscard]] QBrush AnchorBrushFor(std::uint8_t colorIndex, int role) const noexcept;

    /**
     * @brief Returns the colors of a highlight rule. Rules count them from 1.
     *
     * The role is Qt::BackgroundRole or Qt::ForegroundRole. Zero, which keeps the usual color, any other number and any
     * other role give a brush without a color.
     */
    [[nodiscard]] QBrush HighlightBrushFor(std::uint8_t slotIndex, int role) const noexcept;

    /** @brief Whether the theme shows icons in the level column. */
    [[nodiscard]] bool HasLevelColumnOverride() const noexcept;

    /** @brief Whether the theme has strong level colors. */
    [[nodiscard]] bool HasLevelsHighContrast() const noexcept;

    /** @brief Returns the icon of a level, which is null if the theme has none. */
    [[nodiscard]] QIcon IconFor(loglib::LogLevel level) const noexcept;

    /** @brief Returns the background of the pill around an icon, or a brush without a color for no pill. */
    [[nodiscard]] QBrush PillBackgroundFor(loglib::LogLevel level) const noexcept;

    /**
     * @brief Returns the color of the icon of a level.
     *
     * It is the color that the theme gives the pill, or else that of the text of the level, or else that of the window
     * text. A level without an entry for the column has none.
     */
    [[nodiscard]] QBrush PillForegroundFor(loglib::LogLevel level) const noexcept;

    /** @brief The text of the header of the level column. Empty means no text, and no value the usual one. */
    [[nodiscard]] std::optional<QString> LevelColumnHeaderTextOverride() const;

    /** @brief The icon beside the text of that header. Null if the theme has none. */
    [[nodiscard]] QIcon LevelColumnHeaderIcon() const;

private:
    friend ThemeStyle BuildThemeStyle(
        const loglib::Theme &theme, bool highContrast, const QString &sourceDir, bool fromUser
    );

    static constexpr std::size_t LEVEL_SLOTS = loglib::CANONICAL_LEVEL_COUNT + 1;

    void BuildLevels(const loglib::Theme &theme, bool highContrast, const QPalette &palette);
    void BuildAnchors(const loglib::Theme &theme);
    void BuildHighlights(const loglib::Theme &theme);
    /** @brief The header and the icons of the level column, if the theme has them. Call BuildLevels first. */
    void BuildLevelColumn(const loglib::Theme &theme, const QPalette &palette, const QString &sourceDir, bool fromUser);

    std::array<QBrush, LEVEL_SLOTS> mForeground;
    std::array<QBrush, LEVEL_SLOTS> mBackground;
    std::array<QColor, LEVEL_SLOTS> mChartColors;
    std::array<QFont, LEVEL_SLOTS> mFonts;
    std::array<bool, LEVEL_SLOTS> mHasFontStyle{};
    bool mHasAnyFontStyle = false;

    std::array<QBrush, loglib::ANCHOR_PALETTE_SIZE> mAnchorBackground;
    std::array<QBrush, loglib::ANCHOR_PALETTE_SIZE> mAnchorForeground;

    /** @brief The first of these is the color that rules call 1. */
    std::array<QBrush, loglib::HIGHLIGHT_PALETTE_SIZE> mHighlightBackground;
    std::array<QBrush, loglib::HIGHLIGHT_PALETTE_SIZE> mHighlightForeground;

    bool mHasLevelColumnOverride = false;
    bool mHasLevelsHighContrast = false;
    std::optional<QString> mLevelColumnHeaderText;
    QIcon mLevelColumnHeaderIcon;
    std::array<QIcon, LEVEL_SLOTS> mLevelIcons;
    std::array<QBrush, LEVEL_SLOTS> mPillBackground;
    std::array<QBrush, LEVEL_SLOTS> mPillForeground;
};

/**
 * @brief Builds the style of a theme.
 *
 * The icons get the size of the small icons of the application style, and the pixel ratio of the program.
 *
 * @param highContrast Whether rows use the strong level colors, if the theme has some.
 * @param sourceDir The folder of the theme file, for icons with a relative path.
 * @param fromUser Whether the user wrote the theme, which may name icons by an absolute path but not climb out of its
 * folder.
 */
[[nodiscard]] ThemeStyle BuildThemeStyle(
    const loglib::Theme &theme, bool highContrast, const QString &sourceDir = {}, bool fromUser = false
);

} // namespace logapp
