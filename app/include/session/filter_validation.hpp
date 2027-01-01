/**
 * @brief Checks whether a filter fits the columns of a log.
 *
 * A filter that was saved with one log may not fit another one, because the column is missing or has another type.
 * LogSession checks the filters of a loaded configuration with this, and the window checks a filter before it opens the
 * filter editor for it.
 */
#pragma once

#include <loglib/config/filter_expression.hpp>

#include <QString>

#include <optional>
#include <string>
#include <vector>

namespace loglib
{
class LogTable;
}

namespace logapp
{

/** @brief Why a filter does not fit the columns. */
enum class FilterValidationReason
{
    /** @brief No column has the keys of the filter. */
    OutOfRangeRow,
    /** @brief The filter selects no value and would hide every row. */
    EmptyEnumSelection,
    /** @brief The column has a type that the filter cannot test. */
    TypeMismatch,
    /** @brief Neither the begin nor the end of the time range is set. */
    MissingTimeRange,
    /** @brief Neither the minimum nor the maximum is set. */
    MissingNumericRange,
    /** @brief Neither true nor false is selected. */
    MissingBooleanSelection,
};

/** @brief A filter that does not fit, with the column it was meant for. */
struct FilterValidationFailure
{
    /** @brief Why the filter does not fit. */
    FilterValidationReason reason;
    /** @brief The position of the column, or -1 if there is none. */
    int row;
    /** @brief The header of the column. Empty if there is no column, but a column may also have an empty header. */
    std::string columnHeader;
};

/** @brief Describes the reason in words that follow the name of the column in a message. */
[[nodiscard]] QString FilterValidationReasonString(FilterValidationReason reason);

/** @brief Builds the message about the filters of a configuration that were left out. It lists the first ones. */
[[nodiscard]] QString DescribeDroppedFilters(const std::vector<FilterValidationFailure> &dropped);

/** @brief Checks a filter against the columns of the table. Gives nullopt if the filter fits. */
[[nodiscard]] std::optional<FilterValidationFailure> ValidateFilterAgainstColumns(
    const loglib::FilterCondition &filter, const loglib::LogTable &table
);

} // namespace logapp
