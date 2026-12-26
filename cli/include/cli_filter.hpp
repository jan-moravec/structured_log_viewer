#pragma once

#include "commands.hpp"
#include "diagnostics.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/table/log_table.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace loglib
{
struct Column;
}

namespace slp
{

/** @brief Lists column headers for diagnostics. */
[[nodiscard]] std::string AvailableColumnList(const std::vector<loglib::Column> &columns);

/** @brief Resolves a column by header, key, or case-insensitive match. */
[[nodiscard]] int FindColumnByName(const std::vector<loglib::Column> &columns, std::string_view name);

/** @brief Index of the first column with @p type, or -1. */
[[nodiscard]] int FirstColumnOfType(const std::vector<loglib::Column> &columns, loglib::ColumnType type);

/**
 * @brief Index of the column that holds the log levels, or -1.
 *
 * That is the first column typed as a level. When there is none, it is the first column that may hold levels and names
 * one in some row. A log with one row, or with other words among its levels, has no column of the level type, although
 * its levels are readable.
 */
[[nodiscard]] int FindLevelColumn(const loglib::LogTable &table);

/** @brief The level that a cell of the column FindLevelColumn returned names, or Unknown. */
[[nodiscard]] loglib::LogLevel LevelInRow(const loglib::LogTable &table, std::size_t row, std::size_t levelColumn);

/** @brief Whether @p value holds anything. */
[[nodiscard]] bool IsPresent(const loglib::LogValue &value) noexcept;

/**
 * @brief Checks the filter queries, their regular expressions and --since without a table.
 *
 * A live source calls it before it binds or opens anything. Later a bad flag would look like one whose column has not
 * appeared yet, and its rows would be held back. A live source takes no --until, so that is not checked.
 *
 * @param command Subcommand name for error lines.
 * @return A usage failure for the first malformed flag.
 */
[[nodiscard]] std::optional<Failure> CheckFilterSyntax(
    const FilterOptions &filter, const loglib::TimeZoneContext &timeZone, std::string_view command
);

/**
 * @brief Builds the combined row filter from the row flags.
 *
 * A table without rows needs no time or level column, because nothing is left to filter.
 *
 * @param filter Row flags.
 * @param table Loaded table that supplies the time and level columns.
 * @param runtime Process context for time zone resolution.
 * @param command Subcommand name for error lines.
 */
[[nodiscard]] std::expected<loglib::FilterExpression, Failure> BuildRowFilter(
    const FilterOptions &filter, const loglib::LogTable &table, const RuntimeContext &runtime, std::string_view command
);

} // namespace slp
