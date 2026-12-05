/**
 * @brief Table of parsed rows with their column configuration.
 *
 * LogTable holds the rows of static files or a live stream, and the ColumnLayout that describes its columns. AddSource
 * gives it a source, parsers feed it batches through AppendBatch, and FinishTypeDetection ends the input. On the way it
 * decides column types, converts timestamps and evicts old rows of live streams. SetColumnType, SetLayout and
 * MoveColumn apply the changes a user makes. Filters, sorting, exporters and views read the cells.
 *
 * This is part of the table module.
 */
#pragma once

#include "loglib/config/column_layout.hpp"
#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/enum_dictionary.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/line_source.hpp"
#include "loglib/core/log_data.hpp"
#include "loglib/core/log_level.hpp"
#include "loglib/core/row_batch.hpp"
#include "loglib/table/column_type_health.hpp"
#include "loglib/time/time_zone_context.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace loglib
{

namespace internal
{
class ColumnTypeInference;
} // namespace internal

/**
 * @brief Where a Level column belongs: index 1, after the time column at index 0, so rows read as time, severity,
 * message.
 */
inline constexpr size_t CANONICAL_LEVEL_COLUMN_INDEX = 1;

/** @brief What happened to the dictionary or type of an enumeration column. */
enum class EnumColumnChange
{
    /** The dictionary gained values. */
    Grew,
    /** The column became an Enumeration or Level column, or an Enumeration column became a Level column. */
    Promoted,
    /** The column stopped being an Enumeration or Level column. */
    Demoted,
};

/**
 * @brief One change to an enumeration column, as reported by AppendBatch and FinishTypeDetection.
 *
 * The events of one call come in the order a viewer must announce them: the columns that were enumerations before the
 * call in index order, then columns demoted within the call, then columns promoted by a back-fill. Every column index
 * is valid as the table is when the call returns, before any placement is applied. A caller that applies placements
 * must handle the events first.
 */
struct EnumColumnEvent
{
    size_t column = 0;
    EnumColumnChange change = EnumColumnChange::Grew;

    /** True for a promotion found in the columns that the call back-filled. A viewer announces the back-fill first. */
    bool causedByBackfill = false;

    /**
     * For a Demoted Level column: the raw dictionary values each level had before the column was demoted, so saved
     * level filters can be turned into value filters. Empty for every other event.
     */
    std::unordered_map<LogLevel, std::vector<std::string>> levelValuesBeforeDemotion;
};

/** @brief A column that should move because of what a batch added or decided. See LogTable::ResolvePlacement. */
struct ColumnPlacement
{
    enum class Kind
    {
        /** Move a new time column to index 0. */
        TimeToFront,
        /** Move a column that became a Level column to CANONICAL_LEVEL_COLUMN_INDEX, unless another Level column holds
         * it. */
        LevelToCanonicalSlot,
    };

    Kind kind = Kind::TimeToFront;

    /**
     * The index of the column when the call that returned the placement finished. Moving a column shifts the others,
     * so apply the placements of one call in order with ApplyPlacements, which keeps the remaining indices current.
     */
    size_t column = 0;
};

/** @brief A column move from one index to another, as MoveColumn takes it. */
struct ColumnMove
{
    size_t from = 0;
    size_t to = 0;

    /** @brief Where the column at index now sits after this move has been applied. */
    [[nodiscard]] constexpr size_t Follow(size_t index) const noexcept
    {
        if (index == from)
        {
            return to;
        }
        if (from > to && index >= to && index < from)
        {
            return index + 1;
        }
        if (from < to && index > from && index <= to)
        {
            return index - 1;
        }
        return index;
    }
};

/**
 * @brief How a LogTable shows and reads times.
 *
 * Pass the same values to a parser, which ParserOptionsFor does, so the rows the parser converts and the rows the table
 * converts agree. The table never reads the process-wide default zone, so two tables in one process can use different
 * zones.
 */
struct TableTimeSettings
{
    /** @brief The zone in which timestamp cells are formatted. UTC unless set. */
    TimeZoneContext displayZone;

    /** @brief The zone in which the table reads time text without an offset when it converts a column. UTC unless set.
     */
    TimeZoneContext defaultSourceZone;

    /**
     * @brief The "now" for time formats without a year. If empty, the table reads the clock: once for a file, and once
     * per batch for a live stream, so a stream that runs across New Year gives the rows after it the new year.
     */
    std::optional<std::chrono::system_clock::time_point> referenceTime;

    /** @brief The clock read when referenceTime is empty. Empty means the system clock. Tests inject one. */
    std::function<std::chrono::system_clock::time_point()> clock;
};

/**
 * @brief The rows of a log as a table with typed columns, for static files and live streams alike.
 *
 * A LogTable owns the LogData and the column configuration, and turns a row and column number into a value. It also
 * splices streamed batches in and evicts the oldest rows. Type inference and the level rank cache live in
 * ColumnTypeInference, which the table owns and drives; the enumeration dictionaries it fills belong to the LogData.
 * Column health is computed by ComputeColumnTypeHealth.
 *
 * How times are shown and read is one TableTimeSettings value, which moves and Reset keep.
 *
 * The table does not notify anyone of changes. A view over it must announce column moves, row removals and similar
 * changes before calling the mutating member.
 */
class LogTable
{
public:
    LogTable();

    /** @brief An empty table that starts with the given column configuration. */
    explicit LogTable(ColumnLayout layout);

    LogTable(const LogTable &) = delete;
    LogTable &operator=(const LogTable &) = delete;

    /**
     * @brief Moves the table. Its sources and enumeration dictionaries stay at their addresses, so rows stay valid. A
     * moved-from table must be assigned before it is used again.
     */
    LogTable(LogTable &&) noexcept;
    LogTable &operator=(LogTable &&) noexcept;
    ~LogTable();

    /** @brief Removes all rows and sources. The column configuration is kept. */
    void Reset();

    /**
     * @brief Adds a source whose rows the following batches carry, for example the next file of a rotated series.
     *
     * The first source of a table prepares it: rows without a source are dropped, the enumeration state starts over and
     * the "now" of time formats without a year is read. Later sources are appended and nothing is reset. Call Reset to
     * start over. A null source is ignored.
     *
     * A table becomes live when a StreamLineSource is added, first or after a file, and from then on it reads the clock
     * again for each batch. Files and streams get the same early enumeration promotion. The configuration must not
     * change while a parse runs.
     */
    void AddSource(std::unique_ptr<LineSource> source);

    /**
     * @brief What one AppendBatch call changed beyond the new rows.
     *
     * A viewer announces enumEvents in order, then resolves and applies each placement in order. Placements are not
     * finished moves, because each move shifts the columns after it and the Level rule looks at the layout at that
     * moment. Resolve a placement just before applying it.
     */
    struct AppendBatchResult
    {
        size_t rowsAdded = 0;
        size_t columnsAdded = 0;

        /** @brief Inclusive [firstColumn, lastColumn] back-filled by the batch, or nullopt. */
        std::optional<std::pair<size_t, size_t>> backfilledColumns;

        /** @brief Changes to enumeration columns, in the order a viewer announces them. */
        std::vector<EnumColumnEvent> enumEvents;

        /** @brief Column moves, in the order they are applied: new time columns first, then new Level columns. */
        std::vector<ColumnPlacement> placements;

        /** @brief The errors of the batch, moved out of it. They include problems the table found while appending. */
        std::vector<ParseError> errors;
    };

    /**
     * @brief Adds a streamed batch of rows to the table.
     *
     * New keys in the batch become new columns, and new time columns are filled in for the rows already in the table.
     * The result reports every column change: enumeration events, the moves the new columns ask for and the batch
     * errors. Handle the events, then apply the placements with ApplyPlacements or one by one with ResolvePlacement.
     */
    [[nodiscard]] AppendBatchResult AppendBatch(RowBatch batch);

    /**
     * @brief Reports how many rows and columns AppendBatch would add, without changing the table.
     *
     * Use it to tell a view about the growth before calling AppendBatch.
     */
    struct AppendBatchPreview
    {
        size_t newRowCount = 0;
        size_t newColumnCount = 0;
    };
    [[nodiscard]] AppendBatchPreview PreviewAppend(const RowBatch &batch) const;

    /**
     * @brief Moves a column from srcIndex to destIndex.
     *
     * The table does not notify anyone. A view over the table must announce the move before calling this.
     */
    void MoveColumn(size_t srcIndex, size_t destIndex);

    /**
     * @brief The move a placement needs now, or nothing if its column is missing or already in place.
     *
     * It reads the current layout, so call it just before applying the move. After a move, pass the column of every
     * placement still waiting through ColumnMove::Follow.
     */
    [[nodiscard]] std::optional<ColumnMove> ResolvePlacement(const ColumnPlacement &placement) const;

    /** @brief Resolves and applies each placement in order, following the columns each move shifts. No notification. */
    void ApplyPlacements(std::span<const ColumnPlacement> placements);

    /** @brief Reserves room for count line offsets in the file source being filled. Without one it does nothing. */
    void ReserveLineOffsets(size_t count);

    [[nodiscard]] std::string GetHeader(size_t column) const;
    [[nodiscard]] size_t ColumnCount() const;
    [[nodiscard]] LogValue GetValue(size_t row, size_t column) const;

    /**
     * @brief The stored cell of a row in a column, or null if the cell is empty or the row or column does not exist.
     *
     * It reads the same cell as GetValue, without building a LogValue, so a filter or a sort can look at the tag and
     * the payload of a number, a time or an enumeration id directly. The cell of a string is a slice of bytes that only
     * the row's source can resolve, so use GetValue for text. The pointer stays valid until the table changes.
     */
    [[nodiscard]] const CompactLogValue *FindCell(size_t row, size_t column) const noexcept;

    /** @brief The cell as text, formatted with the print format of its column. A missing cell gives an empty string. */
    [[nodiscard]] std::string GetFormattedValue(size_t row, size_t column) const;

    /**
     * @brief Returns a cell as text, formatting it if it is not already a string.
     *
     * A string cell is returned as a view into the file, the source or the dictionary, and stays valid as long as
     * they do. Any other cell is formatted with the column's print format into buffer, and the result is a view of
     * buffer, so keep buffer alive while using it. A missing cell gives an empty view. This does one lookup for both
     * cases, which keeps string filters cheap.
     */
    [[nodiscard]] std::string_view TextAt(size_t row, size_t column, std::string &buffer) const;

    [[nodiscard]] size_t RowCount() const;

    /**
     * @brief The rows and sources behind the table.
     *
     * Read only. The table changes them through its own members (AppendBatch, Reset, EvictPrefixRows), which keep the
     * timestamp back-fill and the enumeration pass in step.
     */
    [[nodiscard]] const LogData &Data() const noexcept;

    /**
     * @brief Holds the read lock of every stream source of a table on the calling thread, so the reads in between take
     * no lock of their own.
     *
     * A filter or an exporter takes one for each chunk of rows. Appends and evictions of every stream wait until it is
     * destroyed, so keep it to one chunk. A table without streams gives an empty scope that holds nothing.
     */
    class StreamReadScope
    {
    public:
        StreamReadScope(StreamReadScope &&) noexcept = default;
        StreamReadScope &operator=(StreamReadScope &&) = delete;
        StreamReadScope(const StreamReadScope &) = delete;
        StreamReadScope &operator=(const StreamReadScope &) = delete;

        /** @brief Releases the locks in the reverse order of taking them. */
        ~StreamReadScope();

    private:
        friend class LogTable;
        StreamReadScope() = default;

        std::vector<std::unique_ptr<StreamLineSource::ReadBatch>> mBatches;
    };

    /** @brief Takes the read lock of every stream source of the table on the calling thread. See StreamReadScope. */
    [[nodiscard]] StreamReadScope LockStreamsForReading() const;

    /**
     * @brief Drops the first count rows.
     *
     * The table does not notify anyone. A view over the table must announce the removal before calling this.
     */
    void EvictPrefixRows(size_t count);

    /**
     * @brief The key index shared by the table and its rows.
     *
     * Parser threads use the mutable overload to intern keys before the batch that uses them is appended. It is the
     * same index as Data().Keys(), and it must not be replaced or cleared while rows still use its ids.
     */
    KeyIndex &Keys();
    const KeyIndex &Keys() const;

    /**
     * @brief The dictionaries of all enumeration columns. A filter picker lists the values of one with
     * Find(keyId)->Values().
     */
    const EnumDictionaryRegistry &EnumDictionaries() const noexcept;

    /**
     * @brief Sets how many distinct values an enumeration column may hold, from 1 to MAX_ENUM_VALUES. Existing
     * dictionaries keep their cap. For tests and tuning.
     */
    void SetEnumValueCap(uint16_t cap) noexcept;

    /** @brief The cap that new enumeration dictionaries get, as set by SetEnumValueCap. */
    [[nodiscard]] uint16_t EnumValueCap() const noexcept;

    /**
     * @brief Sets the longest value that still looks like an enumeration value. Zero turns the limit off. Longer
     * values count against the column's health. For tests and tuning.
     */
    void SetEnumValueMaxLen(uint32_t maxLen) noexcept;

    /** @brief The longest value that still looks like an enumeration value, as set by SetEnumValueMaxLen. */
    [[nodiscard]] uint32_t EnumValueMaxLen() const noexcept;

    /**
     * @brief The enumeration value id of a cell, or nullopt if the cell is not a DictRef. Lets filters compare ids
     * instead of text.
     */
    [[nodiscard]] std::optional<EnumValueId> GetEnumValueId(size_t row, size_t column) const noexcept;

    /**
     * @brief The level of a cell in a Type::Level column.
     *
     * Returns nullopt for other column types, for empty cells, and for values that do not map to a level. Sorting and
     * styling use this, so unmapped values stay unstyled.
     */
    [[nodiscard]] std::optional<LogLevel> LevelAt(size_t row, size_t columnIndex) const noexcept;

    /**
     * @brief Like LevelAt, but a value that exists and does not map to a level gives LogLevel::Unknown.
     *
     * Use it to draw a generic icon for such values. A value whose dictionary id the rank cache has not caught up
     * with yet, which can happen while streaming, also gives Unknown. Nullopt still means there is no value.
     */
    [[nodiscard]] std::optional<LogLevel> LevelOrUnknownAt(size_t row, size_t columnIndex) const noexcept;

    /**
     * @brief Maps each enumeration value id of a Level column to its level.
     *
     * The entry at an id is LogLevel::Unknown if that value does not name a level. Returns null if the column is not a
     * Level column, the index is out of range, or the column's key has not been seen yet. Caches are kept per key, so
     * two Level columns with the same header do not share one.
     */
    [[nodiscard]] const std::vector<LogLevel> *LevelRankCache(size_t columnIndex) const noexcept;

    /**
     * @brief The result of ResolveEnumColumn.
     *
     * - canonicalKey is INVALID_KEY_ID: the column does not exist, has no keys, or its first key is not interned. Skip
     *   enumeration handling.
     * - canonicalKey is valid and dictionary is null: the column is not an enumeration now, so predicates compare
     *   text.
     * - Both are set: the column is an enumeration, and the dictionary can be used directly.
     */
    struct EnumColumnLookup
    {
        KeyId canonicalKey = INVALID_KEY_ID;
        const EnumDictionary *dictionary = nullptr;
    };

    /** @brief Finds the canonical key and the dictionary of a column. Any miss gives a default-constructed lookup. */
    [[nodiscard]] EnumColumnLookup ResolveEnumColumn(size_t columnIndex) const noexcept;

    /**
     * @brief True if the type of a column is still to be detected: it is Any with auto-detect on, and detection has not
     * yet settled it.
     *
     * A column that detection decided as Any, for example because it mixes booleans and numbers, is not waiting. An
     * out-of-range column is not either.
     */
    [[nodiscard]] bool IsAwaitingDetection(size_t columnIndex) const noexcept;

    /** @brief What FinishTypeDetection changed. Handle it as described for AppendBatchResult. */
    struct FinishTypeDetectionResult
    {
        /** @brief Changes to enumeration columns, in index order. */
        std::vector<EnumColumnEvent> enumEvents;

        /** @brief Level columns that should move to CANONICAL_LEVEL_COLUMN_INDEX. */
        std::vector<ColumnPlacement> placements;

        /** @brief Problems the table found while deciding column types. */
        std::vector<ParseError> errors;
    };

    /**
     * @brief Finishes type detection when a parse or stream ends.
     *
     * Columns that are still undecided are promoted to enumerations where the evidence allows. Columns of type Any with
     * auto-detect on get a final type, or stay as they are when there is too little data. Calling it again does nothing
     * more. The caller must act on the result.
     */
    [[nodiscard]] FinishTypeDetectionResult FinishTypeDetection();

    /**
     * @brief Applies a type the user chose for a column: stores it with the auto-detect flag in the layout and converts
     * the rows.
     *
     * A loaded file gets no further batch, so the rows are converted now.
     *
     * - Time: coming from another type, sets the default print format, adds default parse formats if there are none,
     * then converts every row.
     * - Enumeration or Level: creates the dictionary, encodes every cell and refreshes the level cache. A column with
     * auto-detect on that does not fit is demoted.
     * - Any other type: removes the dictionary and cache and turns encoded cells back into strings. Leaving Time clears
     * the print and parse formats.
     *
     * Any with auto-detect on also runs detection over all rows. An out-of-range column is ignored and gives Any. The
     * caller announces the change to a view.
     *
     * @return The type of the column afterwards.
     */
    ColumnType SetColumnType(size_t columnIndex, ColumnType type, bool autoDetect);

    /**
     * @brief Replaces the columns and refreshes what the table keeps per column.
     *
     * Rows are not converted, and rows already in the table are not detected again. Detection forgets what it decided,
     * so the columns it owns are decided again from the next batch on.
     *
     * The table does not notify anyone, and the layout must not change while a parse runs.
     */
    void SetLayout(ColumnLayout layout);

    /** @brief Checks whether the data of a column fits its configured type. See ComputeColumnTypeHealth. */
    [[nodiscard]] ColumnTypeHealth ComputeColumnTypeHealth(size_t columnIndex) const;

    /** @brief Replaces the time settings. Rows that were already converted keep their values. */
    void SetTimeSettings(TableTimeSettings settings);

    [[nodiscard]] const TableTimeSettings &TimeSettings() const noexcept;

    /**
     * @brief The "now" the table is converting with: the reference time of the settings, or the last reading of the
     * clock. Give it to the parse of a file, so the parser and the table agree.
     */
    [[nodiscard]] std::chrono::system_clock::time_point CurrentReferenceTime() const noexcept;

    /**
     * @brief The columns. Change them through the table: SetColumnType, SetColumnHeader, SetColumnVisible, MoveColumn
     * and SetLayout, so the rows and the caches of the table stay in step with them.
     */
    const ColumnLayout &Layout() const;

    /** @brief Sets the header a view shows for a column. An out-of-range column is ignored. */
    void SetColumnHeader(size_t columnIndex, std::string header);

    /** @brief Shows or hides a column in a view. The rows keep its values. An out-of-range column is ignored. */
    void SetColumnVisible(size_t columnIndex, bool visible);

    /** @brief Returns the messages about print formats the layout replaced since the last call, and clears them. */
    [[nodiscard]] std::vector<std::string> TakeLayoutWarnings();

private:
    /** @brief The index of the first column that uses kid, or nullopt. The search is linear, which is fine for a few
     * dozen columns. */
    [[nodiscard]] std::optional<size_t> FindColumnIndexByKey(KeyId kid) const noexcept;

    /**
     * @brief Formats a cell with the column's print format and the display zone. It does not throw: a print format that
     * the value does not accept gives the value's plain text.
     */
    [[nodiscard]] std::string FormatLogValue(const std::string &format, const LogValue &value) const;

    /** @brief Appends the text that FormatLogValue returns to out. Out keeps its text before the call. */
    void AppendFormattedValue(std::string &out, const std::string &format, const LogValue &value) const;

    /** @brief Brings the rows of a column in line with the type now in the layout. */
    void ConvertColumn(size_t columnIndex, ColumnType previousType);

    void RefreshColumnKeyIds();
    void RefreshColumnKeyIdsForKeys(const std::vector<std::string> &newKeys);

    /**
     * @brief An Enumeration or Level column as it was before a batch: enough to tell afterwards what happened to it.
     */
    struct EnumColumnSnapshot
    {
        KeyId key = INVALID_KEY_ID;
        const EnumDictionary *dictionary = nullptr;
        size_t column = 0;
        uint16_t sizeBefore = 0;
        ColumnType typeBefore = ColumnType::Any;
    };

    /** @brief The current time from the injected clock, or from the system clock. */
    [[nodiscard]] std::chrono::system_clock::time_point ReadClock() const;

    /** @brief What the steps of one AppendBatch call hand to each other. */
    struct BatchInProgress;

    /**
     * @brief Records the enumeration columns as they are before the batch, so BuildEnumEvents can tell what happened to
     * them.
     *
     * Only Enumeration and Level columns with a dictionary are recorded, so a table without them pays one pass over the
     * column types.
     */
    void SnapshotEnumColumns();

    /** @brief Adds a column for each new key that no column shows yet. It runs before the rows are appended. */
    void AddColumnsForNewKeys(const std::vector<std::string> &newKeys);

    /** @brief Moves the rows and line offsets of the batch into the LogData and looks up the ids of the new keys. */
    void AppendRows(BatchInProgress &progress);

    /** @brief Converts the time columns the parser did not convert: all rows when a key is first seen, then only the
     * new rows of each batch. */
    void ConvertTimeColumns(BatchInProgress &progress);

    /** @brief Lets type inference encode, promote and demote columns for the new rows. */
    void InferColumnTypes(BatchInProgress &progress);

    /** @brief Fills in the enumeration events, in the order a viewer announces them. */
    void BuildEnumEvents(BatchInProgress &progress, AppendBatchResult &result) const;

    /** @brief Fills in the placements: new time columns first, then new Level columns. */
    void PlanColumnPlacements(const BatchInProgress &progress, AppendBatchResult &result) const;

    LogData mData;
    ColumnLayout mLayout;

    TableTimeSettings mTimeSettings;
    /** @brief The "now" the table converts with. */
    std::chrono::system_clock::time_point mReferenceTime = std::chrono::system_clock::now();
    /** @brief True while the table holds a live stream, whose batches read the clock again. */
    bool mLiveSource = false;

    /** @brief The key ids of each column, indexed by column. */
    std::vector<std::vector<KeyId>> mColumnKeyIds;

    /**
     * @brief The time keys that the table converts itself, because the parser did not. The table has converted the rows
     * it already held once, and converts each later batch as it arrives.
     */
    std::unordered_set<KeyId> mTableConvertedTimeKeys;

    /**
     * @brief Type inference, enumeration encoding and the level cache. It owns the dictionaries, which LineSources
     * borrow.
     */
    std::unique_ptr<internal::ColumnTypeInference> mInference;

    /** @brief The snapshot of the running AppendBatch call. It is kept between calls so a steady stream does not
     * allocate. */
    std::vector<EnumColumnSnapshot> mEnumSnapshot;
};

} // namespace loglib
