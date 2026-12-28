/**
 * @brief Decides how the rows of a log look: their colors, fonts, level icons and tooltips.
 *
 * Several things can color a row. An anchor of the user wins over a highlight rule, and that wins over the color of
 * the level. LogModel answers the roles for painting with this class, so that the model itself only knows the table.
 */
#pragma once

#include "models/level_column.hpp"
#include "models/row_anchors.hpp"

#include <loglib/core/log_level.hpp>
#include <loglib/table/log_table.hpp>

#include <QBrush>
#include <QVariant>

#include <optional>

class HighlightRuleSet;
class ThemeControl;

/** @brief Answers the painting roles of Qt for the cells of a table. */
class RowAppearance
{
public:
    /** @brief All objects must outlive this one. Without a theme, only the fonts of highlight rules apply. */
    RowAppearance(
        const loglib::LogTable &table,
        const RowAnchors &anchors,
        const LevelColumn &levelColumn,
        const HighlightRuleSet *highlights,
        const ThemeControl *theme
    );

    /** @brief Returns the value for a role such as Qt::BackgroundRole. The cell must exist. */
    [[nodiscard]] QVariant Value(int row, int column, int role) const;

    /** @brief Returns the color of the anchor of a row as a brush, or an invalid variant if it has none. */
    [[nodiscard]] QVariant AnchorColor(int row) const;

private:
    /** @brief The color for Qt::BackgroundRole or Qt::ForegroundRole. */
    [[nodiscard]] QVariant Brush(int row, int role) const;
    [[nodiscard]] QBrush AnchorBrush(int row, int role) const;
    [[nodiscard]] QBrush HighlightBrush(int row, int role) const;
    [[nodiscard]] QVariant Font(int row) const;
    [[nodiscard]] QVariant LevelIcon(int row, int column) const;
    [[nodiscard]] QVariant ToolTip(int row, int column) const;

    /** @brief The level of a row, or nothing if its text is not a known level. */
    [[nodiscard]] std::optional<loglib::LogLevel> LevelOf(int row) const noexcept;

    /** @brief The level as it is shown. Text that is not a known level counts as the unknown one. */
    [[nodiscard]] std::optional<loglib::LogLevel> ShownLevelOf(int row) const noexcept;

    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    const loglib::LogTable &mTable;
    const RowAnchors &mAnchors;
    const LevelColumn &mLevelColumn;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
    const HighlightRuleSet *mHighlights;
    const ThemeControl *mTheme;
};
