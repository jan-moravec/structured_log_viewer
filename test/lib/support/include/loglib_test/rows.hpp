/**
 * @brief Builds small tables of hand-made rows for the tests of row comparison, ordering and filtering.
 *
 * Those tests need a table with exact cell values of one type and no parser in between. SingleColumnTable makes one
 * from a list of values. Rows themselves are built with test_common::MakeLine.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/core/log_value.hpp>
#include <loglib/table/log_table.hpp>

#include <string>
#include <vector>

namespace loglib_test
{

/**
 * @brief A one-column table whose rows hold the given values, one row each.
 *
 * The column has the given type, and its key and header are columnKey. The rows read their raw text from an indexed
 * memory source, so the text of each row is empty. Type detection is not run: the column keeps the type it was given.
 */
[[nodiscard]] loglib::LogTable SingleColumnTable(
    const std::string &columnKey,
    loglib::ColumnType type,
    const std::vector<loglib::LogValue> &values,
    std::string printFormat = "{}"
);

} // namespace loglib_test
