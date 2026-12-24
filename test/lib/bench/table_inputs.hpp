/**
 * @brief The tables that the table, sort and filter benchmarks read.
 *
 * Those three benchmark files read the same kinds of table, so the builders live here. Every Shared function gives the
 * same input to every caller, so a table is built once however many files read it. The rows come from fixed seeds, so
 * every run reads the same ones.
 */
#pragma once

#include "benchmark_common.hpp"

#include <loglib/query/internal/row_compare.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/temp_dir.hpp>

#include <cstddef>
#include <memory>

namespace bench
{

/**
 * @brief The columns of a mixed table.
 */
inline constexpr std::size_t TIME_COLUMN = 0;
inline constexpr std::size_t MESSAGE_COLUMN = 1;
inline constexpr std::size_t COUNT_COLUMN = 2;
inline constexpr std::size_t RATIO_COLUMN = 3;
inline constexpr std::size_t REGION_COLUMN = 4;
/**
 * @brief Only in the table that is built with text columns.
 */
inline constexpr std::size_t PATH_COLUMN = 5;
inline constexpr std::size_t SPACED_COLUMN = 6;

/**
 * @brief The rows of a single-column table.
 */
inline constexpr std::size_t ROW_COUNT = 1'000'000;

/**
 * @brief A table and the number of its rows that hold a timeout message, which the filters look for.
 */
struct MixedTable
{
    // The table reads from an empty file on disk, not an empty memory source: the cell formatting figures are 3 to 7
    // percent slower with a memory source.
    test_common::TempDir directory{"table_bench"};
    std::unique_ptr<loglib::LogTable> table;
    std::size_t rows = 0;
    std::size_t timeoutRows = 0;
};

using SharedMixed = std::shared_ptr<LazyInput<MixedTable>>;

/**
 * @brief A table with a Time, a String, an Integer, a Floating and an Enumeration column, at the rows of the tier.
 */
SharedMixed SharedMixedTable(const Tier &tier);

/**
 * @brief The mixed table with a path column and a column with doubled spaces, for the sorts and filters that need them.
 */
SharedMixed SharedTextTable(const Tier &tier);

/**
 * @brief A table of rows from a live stream with one String column of messages.
 */
SharedMixed SharedStreamTable(const Tier &tier);

/**
 * @brief A table of one column, with the dictionary and the sort rank of an enumeration column.
 */
struct TableInput
{
    std::unique_ptr<loglib::LogTable> table;
    const loglib::EnumDictionary *dict = nullptr;
    std::unique_ptr<loglib::internal::EnumSortRank> rank;

    loglib::LogTable &Table() const
    {
        return *table;
    }
};

using SharedTable = std::shared_ptr<LazyInput<TableInput>>;

/**
 * @brief ROW_COUNT rows of an Enumeration column named region, with four values.
 */
SharedTable SharedEnumTable();

/**
 * @brief ROW_COUNT rows of a Level column, with the six canonical levels.
 */
SharedTable SharedLevelTable();

/**
 * @brief ROW_COUNT rows of a String column with a few message templates.
 */
SharedTable SharedStringTable();

/**
 * @brief ROW_COUNT rows of a String column with 1,000 long messages that repeat, too many for an enumeration column.
 */
SharedTable SharedRepeatedTextTable();

} // namespace bench
