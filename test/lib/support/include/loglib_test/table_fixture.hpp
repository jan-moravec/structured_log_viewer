/**
 * @brief Helpers that fill a LogTable in a test without reading what the append reports.
 *
 * Many tests only fill a table to exercise something else. AppendBatch and FinishTypeDetection return the column moves
 * and enumeration demotions they made, and the library marks those results nodiscard so real callers cannot drop them
 * by accident. A test that does not need them goes through these helpers, which say so once.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/table/log_table.hpp>

#include <cstddef>
#include <optional>
#include <utility>

namespace loglib_test
{

/** @brief Appends the batch to the table and ignores the report of the append. */
inline void AppendFixtureBatch(loglib::LogTable &table, loglib::RowBatch batch)
{
    (void)table.AppendBatch(std::move(batch));
}

/** @brief Finishes the type detection of the table and ignores the report. */
inline void FinalizeFixture(loglib::LogTable &table)
{
    (void)table.FinishTypeDetection();
}

/** @brief The inclusive range of columns whose rows the append rewrote, if it reported one. */
inline std::optional<std::pair<std::size_t, std::size_t>> RewrittenColumns(
    const loglib::LogTable::AppendBatchResult &result
)
{
    for (const loglib::ColumnEvent &event : result.events)
    {
        if (event.kind == loglib::ColumnEvent::Kind::RowsRewritten)
        {
            return std::pair{event.firstColumn, event.lastColumn};
        }
    }
    return std::nullopt;
}

} // namespace loglib_test
