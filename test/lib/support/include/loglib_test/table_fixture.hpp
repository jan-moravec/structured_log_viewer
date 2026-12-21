#pragma once

#include <loglib/table/log_table.hpp>

#include <cstddef>
#include <optional>
#include <utility>

namespace loglib_test
{

// Test fixtures often fill a table only to exercise something else, and never look at the column moves and enumeration
// demotions that AppendBatch and FinishTypeDetection report. The production API is [[nodiscard]] so real callers
// cannot drop that result by accident; fixtures that do not need it go through these helpers, which say so once.

inline void AppendFixtureBatch(loglib::LogTable &table, loglib::RowBatch batch)
{
    (void)table.AppendBatch(std::move(batch));
}

inline void FinalizeFixture(loglib::LogTable &table)
{
    (void)table.FinishTypeDetection();
}

// The inclusive range of columns whose rows the call rewrote, if it reported one.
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
