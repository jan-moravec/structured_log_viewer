/**
 * @brief Builds and fills the tables that tests work on.
 *
 * AppendFixtureBatch and FinalizeFixture fill a LogTable for a test that does not read what the append reports. The
 * library marks those reports nodiscard so real callers cannot drop them by accident, and these helpers say once that a
 * test may. SingleColumnTable makes a table of exact cell values of one type for the tests of row comparison, ordering
 * and filtering. TableFromData and AppendData feed hand-made rows through the same path a parser uses, for tests that
 * need cells no parser would give. Tests that can use a real file use LoadFile instead.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/config/column_layout.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/table/log_table.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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

/**
 * @brief Adds the sources and rows of data to table as one batch and maps the keys of data onto the table's keys.
 *
 * Later calls on a table append to it. Keys the table has no column for become new columns at
 * the end. Type detection is not finished, so call LogTable::FinishTypeDetection when the last data is in.
 */
void AppendData(loglib::LogTable &table, loglib::LogData data);

/**
 * @brief A table that starts with the given configuration and holds data, with type detection finished.
 */
[[nodiscard]] loglib::LogTable TableFromData(loglib::LogData data, loglib::ColumnLayout configuration);

} // namespace loglib_test
