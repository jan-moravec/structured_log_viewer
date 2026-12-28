/**
 * @brief Checks whether a column's data matches its configured type.
 *
 * ComputeColumnTypeHealth walks the rows and counts the values that do not fit the declared type of their column. The
 * diagnostics view calls it on demand. It keeps no state and does not slow down parsing.
 *
 * This is part of the table module.
 */
#pragma once

#include "loglib/config/column.hpp"
#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/log_line.hpp"

#include <span>
#include <vector>

namespace loglib
{

/**
 * @brief How well the data of one column fits the type configured for it.
 *
 * It is computed on request by walking the column once, so nothing is tracked while parsing.
 */
struct ColumnTypeHealth
{
    /** @brief Number of rows in the table. */
    size_t totalSlots = 0;
    /** @brief Number of rows where the column has a value. */
    size_t presentSlots = 0;
    /**
     * @brief Number of present values that fit the configured type.
     *
     * Type::Any accepts every present value. For Enumeration and Level columns only encoded values fit, so a value
     * that is still plain text counts as present but not matching. That is how a column the user set to an enumeration
     * shows values that were too long or over the dictionary cap. Detection accepts a few of them, so for a column with
     * autoDetect on they are no reason to warn.
     */
    size_t matchingSlots = 0;

    [[nodiscard]] constexpr bool operator==(const ColumnTypeHealth &) const = default;
};

/**
 * @brief Returns whether a cell of this kind is a valid value for a column of the declared type.
 *
 * It follows what sorting and filtering accept for each type. An empty cell never matches.
 */
[[nodiscard]] bool TagMatchesType(CompactTag tag, ColumnType declaredType) noexcept;

/**
 * @brief Counts the present and the type-matching values of each column, and returns one result per column.
 *
 * A column none of whose keys is interned gives zero for both counts, with totalSlots set to the number of rows.
 * The rows are not kept. It walks the rows once for all columns, on the worker threads, so one call for several columns
 * is faster than one call each.
 *
 * @param keys The index used to look up the keys of the columns.
 */
[[nodiscard]] std::vector<ColumnTypeHealth> ComputeColumnTypeHealth(
    std::span<const LogLine> lines, const KeyIndex &keys, std::span<const Column> columns
);

/** @brief Counts the present and the type-matching values of a single column. */
[[nodiscard]] ColumnTypeHealth ComputeColumnTypeHealth(
    std::span<const LogLine> lines, const KeyIndex &keys, const Column &column
);

} // namespace loglib
