/**
 * @brief Decides what the column headers of a log show: their text, icons and tooltips.
 *
 * A header has one icon next to its text. The warning about values that do not match the type chosen for the column is
 * the most important one, and then the funnel of a filtered column. The level column has the icon of the theme in place
 * of the funnel, and LogHeaderView draws the funnel after the text. LogModel answers the roles for its headers with
 * this class.
 */
#pragma once

#include "models/level_column.hpp"

#include <loglib/table/column_type_health.hpp>
#include <loglib/table/log_table.hpp>

#include <QIcon>
#include <QStringList>
#include <QVariant>

#include <optional>
#include <utility>
#include <vector>

namespace logapp
{

class ThemeControl;

/** @brief Answers the roles of Qt for the column headers of a table. */
class HeaderAppearance
{
public:
    /** @brief All objects must outlive this one. */
    HeaderAppearance(const loglib::LogTable &table, const LevelColumn &levelColumn, const ThemeControl &theme);

    /**
     * @brief Sets the titles of the filters of each column. They are listed in the tooltip.
     *
     * @return The first and the last column that changed, or nothing if all are the same.
     */
    [[nodiscard]] std::optional<std::pair<int, int>> SetFilterTitles(std::vector<QStringList> titles);

    [[nodiscard]] bool HasFilter(int column) const noexcept;

    /**
     * @brief Returns the value for a role. The column must exist.
     *
     * @param health How many values match the type of the column, if that is known.
     * @param isReading Whether rows still arrive. The columns cannot be moved then, and the tooltip says so.
     */
    [[nodiscard]] QVariant Value(
        int column, int role, const std::optional<loglib::ColumnTypeHealth> &health, bool isReading
    ) const;

private:
    [[nodiscard]] QVariant Text(int column) const;
    /** @brief Whether a column shows level icons and the theme has one for its header. */
    [[nodiscard]] bool HasLevelIcon(int column) const;
    [[nodiscard]] QVariant Icon(int column, const std::optional<loglib::ColumnTypeHealth> &health) const;
    [[nodiscard]] QString ToolTip(
        int column, const std::optional<loglib::ColumnTypeHealth> &health, bool isReading
    ) const;

    /** @brief Returns the funnel in the color of the text. It is drawn again when the theme or the screen changed. */
    [[nodiscard]] const QIcon &Funnel() const;

    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    const loglib::LogTable &mTable;
    const LevelColumn &mLevelColumn;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
    const ThemeControl *mTheme;
    std::vector<QStringList> mFilterTitles;

    /** @brief What the funnel was drawn for. */
    struct FunnelLook
    {
        QRgb color = 0;
        int size = 0;
        qreal scale = 0;

        friend bool operator==(const FunnelLook &, const FunnelLook &) = default;
    };
    mutable QIcon mFunnel;
    mutable std::optional<FunnelLook> mFunnelLook;
};

} // namespace logapp
