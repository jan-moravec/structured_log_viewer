/**
 * @brief Makes a filter from the value of a cell.
 *
 * The menu of a row and the menu of the record details let the user show or hide all rows with the same value. The
 * filter compares the value in the log, which the table shows only in part if it is long or has several lines.
 */
#pragma once

#include <loglib/config/filter_expression.hpp>

#include <cstddef>
#include <optional>

namespace loglib
{
class LogTable;
}

namespace logapp
{

/**
 * @brief Returns the condition that accepts the rows with the value of a cell.
 *
 * There is none for an empty cell, for a value that does not have the type of its column, and for a time, where a range
 * is more useful.
 */
[[nodiscard]] std::optional<loglib::FilterCondition> ConditionForCell(
    const loglib::LogTable &table, std::size_t row, std::size_t column
);

} // namespace logapp
