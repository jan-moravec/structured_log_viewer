/**
 * @brief Builds compiled filter expressions by hand for the tests and benchmarks of row filtering.
 *
 * A compiled expression normally comes from the filter compiler. The tests of the predicates and of expression
 * evaluation want to say exactly which leaf they use, so CompiledEnumLeaf builds one directly. It does not use Catch,
 * so the benchmarks can call it too.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace loglib_test
{

/**
 * @brief A compiled expression with one leaf that accepts the rows whose enumeration value is one of selectedValues.
 *
 * The column must be an enumeration column of the table. Throws std::logic_error when the column has no key or no
 * dictionary. The leaf copies what it needs from selectedValues, so they may go away afterwards.
 */
[[nodiscard]] loglib::CompiledFilterExpression CompiledEnumLeaf(
    const loglib::LogTable &table, std::size_t columnIndex, const std::vector<std::string> &selectedValues
);

} // namespace loglib_test
