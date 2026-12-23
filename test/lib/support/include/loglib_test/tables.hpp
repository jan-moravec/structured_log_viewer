/**
 * @brief Builds and fills the tables that tests work on.
 *
 * AppendFixtureBatch and FinalizeFixture fill a LogTable for a test that does not read what the append reports. The
 * library marks those reports nodiscard so real callers cannot drop them by accident, and these helpers say once that a
 * test may. SingleColumnTable makes a table of exact cell values of one type for the tests of row comparison, ordering
 * and filtering. TableFromData and AppendData feed hand-made rows through the same path a parser uses, for tests that
 * need cells no parser would give. BuildRowBatch, BuildEnumBatch and MakeStreamBatch make the batches of the tests that
 * append to a table step by step. Tests that can use a real file use LoadFile instead.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/line_source.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse_sink.hpp>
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
 * @brief A sink that appends every batch to a table, as the CLI does.
 *
 * The table must outlive the sink. Type detection is not finished, so call LogTable::FinishTypeDetection after the
 * parse when the test needs the final column types.
 */
class AppendingSink final : public loglib::ParseSink
{
public:
    explicit AppendingSink(loglib::LogTable &table)
        : mTable(&table)
    {
    }

    loglib::KeyIndex &Keys() override
    {
        return mTable->Keys();
    }

    void OnBatch(loglib::RowBatch batch) override
    {
        const auto result = mTable->AppendBatch(std::move(batch));
        if (RewrittenColumns(result).has_value())
        {
            tableConvertedColumns = true;
        }
    }

    void OnFinished(bool /*cancelled*/) override
    {
    }

    /** @brief Set when a batch made the table rewrite the cells of a column. */
    bool tableConvertedColumns = false;

private:
    loglib::LogTable *mTable;
};

/**
 * @brief A one-column table whose rows hold the given values, one row each.
 *
 * The column has the given type, and its key and header are columnKey. The rows read their raw text from an indexed
 * memory source, so the text of each row is empty. An Any column does not detect a type. An enumeration column under a
 * level key still becomes a level column.
 */
[[nodiscard]] loglib::LogTable SingleColumnTable(
    const std::string &columnKey,
    loglib::ColumnType type,
    const std::vector<loglib::LogValue> &values,
    std::string printFormat = "{}"
);

/** @brief A table with the given columns and one empty memory source, for a test that appends batches itself. */
struct TableWithSource
{
    explicit TableWithSource(std::vector<loglib::Column> columns = {});

    loglib::LogTable table;

    /** @brief The source that the rows of the batches name. The table owns it. */
    loglib::FileLineSource *source = nullptr;
};

/**
 * @brief Adds the sources and rows of data to table as one batch and maps the keys of data onto the table's keys.
 *
 * Later calls on a table append to it. Keys the table has no column for become new columns at the end. Type detection
 * is not finished, so call LogTable::FinishTypeDetection when the last data is in.
 */
void AppendData(loglib::LogTable &table, loglib::LogData data);

/**
 * @brief A table that starts with the given configuration and holds data, with type detection finished.
 */
[[nodiscard]] loglib::LogTable TableFromData(loglib::LogData data, loglib::ColumnLayout configuration);

/**
 * @brief A batch with one row for each list of key and value pairs, on the given source.
 *
 * The keys are interned in keys. The batch announces as new every key from id prevKeyCount on, so pass keys.Size() to
 * announce only the keys these rows add, and 0 to announce all of them.
 */
[[nodiscard]] loglib::RowBatch BuildRowBatch(
    loglib::KeyIndex &keys,
    loglib::LineSource &source,
    const std::vector<std::vector<std::pair<std::string, loglib::LogValue>>> &lines,
    std::size_t prevKeyCount,
    std::size_t firstLineNumber
);

/**
 * @brief A batch of rowCount rows whose one string cell, under columnKey, cycles through values.
 *
 * Use it to fill a column past the point where type detection settles on a type. With announceNewKey every key of the
 * index is announced as new, and without it none is.
 */
[[nodiscard]] loglib::RowBatch BuildEnumBatch(
    loglib::KeyIndex &keys,
    loglib::LineSource &source,
    const std::string &columnKey,
    const std::vector<std::string> &values,
    std::size_t firstLineNumber,
    std::size_t rowCount,
    bool announceNewKey
);

/** @brief A layout with one column for key, whose type is still to be detected. */
[[nodiscard]] loglib::ColumnLayout MakeUnknownColumnManager(const std::string &key);

/**
 * @brief A batch of count live rows, each holding its line id as an integer under valueKey.
 *
 * Each row is also appended to streamSource, so its raw text can be read back. The source must be at firstLineId, or
 * the function throws std::logic_error. Set declareNewKey on the first batch of a table, so the table adds the column.
 * The batch then announces a key named value, so valueKey must be the id of that name.
 */
[[nodiscard]] loglib::RowBatch MakeStreamBatch(
    loglib::StreamLineSource &streamSource,
    loglib::KeyId valueKey,
    std::size_t firstLineId,
    std::size_t count,
    bool declareNewKey
);

} // namespace loglib_test
