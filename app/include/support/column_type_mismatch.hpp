/**
 * @brief Decides whether a column has values of the wrong type that the user should know about.
 *
 * The header, the sort entries, the status bar, the diagnostics and the column editor all point out such a column. They
 * ask here, so that they agree. LogModel::ColumnHealth has the counts.
 */
#pragma once

#include <loglib/config/column.hpp>
#include <loglib/table/column_type_health.hpp>

#include <optional>

namespace logapp
{

/**
 * @brief Returns whether values of a column do not fit a type that was chosen for it, by the user or a configuration.
 *
 * A detected type never counts. Detection accepts a few values that do not fit, and the user can do nothing about them.
 *
 * @param health How many values fit the type, if that is known.
 */
[[nodiscard]] inline bool HasTypeMismatch(
    const loglib::Column &column, const std::optional<loglib::ColumnTypeHealth> &health
)
{
    return !column.autoDetect && health.has_value() && health->presentSlots > health->matchingSlots;
}

} // namespace logapp
