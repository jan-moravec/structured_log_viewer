/**
 * @brief Counts the levels of a list of rows, grouped by where the rows are in the list.
 *
 * An overview strip next to a log shows where the errors and warnings are. It divides the visible rows into one bucket
 * per pixel and draws the levels of each bucket. CountLevelsByPosition fills those buckets in one parallel scan, which
 * is fast enough to repeat while a large file is still loading.
 *
 * This is part of the query module. It reads levels from a LogTable and shares LevelBucket with the time histogram,
 * which groups rows by time instead.
 */
#pragma once

#include "loglib/query/time_histogram.hpp"

#include <cstddef>
#include <span>

namespace loglib
{

class LogTable;

/**
 * @brief Counts the levels of rows in buckets that each cover an equal share of the list.
 *
 * With n rows and m buckets, the row at position i is counted in bucket i * m / n, rounded down. The previous content
 * of the buckets is replaced. A row without a known level is counted as LogLevel::Unknown, and so is every row if the
 * column is not a Level column or does not exist, and a row that is not in the table.
 *
 * It uses the worker threads. The table must not change during the call.
 *
 * @param rows Rows of the table in display order, so a filtered or sorted view can be counted as well.
 */
void CountLevelsByPosition(
    const LogTable &table, size_t levelColumn, std::span<const size_t> rows, std::span<LevelBucket> buckets
);

} // namespace loglib
