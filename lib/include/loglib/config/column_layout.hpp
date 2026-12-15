/**
 * @brief The columns of a table and the operations that change them.
 *
 * ColumnLayout holds the ordered list of Column values that a table shows. It adds columns for new keys, moves, renames
 * and retypes them, and keeps their print formats valid. A table owns one layout and nothing else of a configuration:
 * the filter, sort, anchors and highlight rules belong to the session that shows the table and find their columns by
 * keys, so editing the layout never has to touch them.
 *
 * This is part of the config module. LogConfiguration saves the columns of a layout to a file.
 */
#pragma once

#include "loglib/config/column.hpp"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace loglib
{

/** @brief The ordered columns of a table, with the operations that edit them. */
class ColumnLayout
{
public:
    ColumnLayout() = default;

    /**
     * @brief Starts with the given columns. Like SetColumns, it checks the print formats and reports a replaced one
     * through TakeWarnings.
     */
    explicit ColumnLayout(std::vector<Column> columns);

    /** @brief The columns, in display order. */
    [[nodiscard]] const std::vector<Column> &Columns() const;

    /**
     * @brief Replaces all columns in one step.
     *
     * A print format that no value type accepts, such as {:q}, is replaced by {} and reported once through
     * TakeWarnings. Time formats are not checked.
     */
    void SetColumns(std::vector<Column> columns);

    /** @brief Removes every column, as for a new session. */
    void Reset();

    /** @brief Returns the messages about print formats replaced since the last call, and clears them. */
    [[nodiscard]] std::vector<std::string> TakeWarnings();

    /**
     * @brief Adds columns for keys that no column uses yet, and makes keys that look like timestamps Time columns.
     * Existing column indices do not change.
     */
    void AppendKeys(const std::vector<std::string> &newKeys);

    /** @brief How many columns AppendKeys would add for these keys. Changes nothing. */
    size_t CountAppendableKeys(const std::vector<std::string> &newKeys) const;

    /**
     * @brief Moves a column from srcIndex to destIndex. Filters, highlight rules and the sort find columns by their
     * keys, so they follow the column.
     */
    void MoveColumn(size_t srcIndex, size_t destIndex);

    /**
     * @brief Changes the type of a column. It converts no rows, so for a table with rows use LogTable::SetColumnType.
     * Like the other column setters, it does nothing for an index out of range.
     */
    void SetColumnType(size_t columnIndex, ColumnType type);

    /** @brief Hands the column to the auto-detector with true, or fixes it at its current type with false. */
    void SetColumnAutoDetect(size_t columnIndex, bool autoDetect);

    /** @brief Shows or hides the column in a view. The column stays in the table. */
    void SetColumnVisible(size_t columnIndex, bool visible);

    /** @brief Renames the column title. The keys identify the column, so renaming is safe at any time. */
    void SetColumnHeader(size_t columnIndex, std::string header);

    /**
     * @brief Sets how values are shown. A column fixed as a Time column needs a time format here, or its cells show
     * the raw text.
     */
    void SetColumnPrintFormat(size_t columnIndex, std::string printFormat);

    /**
     * @brief Sets the time formats to try. Without them, converting a Time column goes through the rows and converts
     * nothing.
     */
    void SetColumnParseFormats(size_t columnIndex, std::vector<std::string> parseFormats);

private:
    /**
     * @brief Replaces print formats that no value type accepts with {} and records a warning for each. A Time column
     * holds a time format, which is kept as written, and an empty one gets the default time format.
     */
    void SanitizePrintFormats();

    void EnsureKeyCacheBuilt() const;
    bool IsKeyInAnyColumnCached(const std::string &key) const;

    std::vector<Column> mColumns;

    /** @brief Messages about print formats that were replaced. TakeWarnings hands them out once. */
    std::vector<std::string> mWarnings;

    /** @brief Every key that any column uses. It is rebuilt when mCacheStale is set, which the setters do. */
    mutable std::unordered_set<std::string> mKeysInColumns;
    mutable bool mCacheStale = true;
};

/**
 * @brief The index of the first Time column, or nullopt. That column is the one used as the timestamp of a row, for
 * example for summaries and time filters.
 */
[[nodiscard]] std::optional<size_t> FirstTimeColumnIndex(const ColumnLayout &layout);

/**
 * @brief Finds the first column whose keys include all of the given keys. Sorting, filters and highlight rules all use
 * it, so they find columns the same way.
 *
 * It returns the index of that column, or nullopt if no column matches and for an empty list of keys.
 */
[[nodiscard]] std::optional<size_t> FindColumnByKeys(
    const std::vector<std::string> &keys, const std::vector<Column> &columns
) noexcept;

/**
 * @brief The indices of the visible columns, in display order.
 *
 * Only Column::visible matters. Hidden columns stay in the layout and are left out of the result. If all columns are
 * hidden, the result is empty. Exporters and views use it to decide what to show or write.
 *
 * A row that lacks a key is not handled here. CSV and Markdown output still write the column, with an empty cell. JSON
 * Lines output leaves out keys that the row does not have, and with includeAllFieldsForJson it writes every field the
 * row has.
 */
[[nodiscard]] std::vector<std::size_t> VisibleColumnIndices(std::span<const Column> columns);

/** @brief The indices of the visible columns of a layout, in display order. */
[[nodiscard]] std::vector<std::size_t> VisibleColumnIndices(const ColumnLayout &layout);

} // namespace loglib
