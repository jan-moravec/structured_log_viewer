#include "loglib/table/log_table.hpp"

#include "loglib/core/compact_log_value.hpp"
#include "loglib/table/internal/column_key_id_cache.hpp"
#include "loglib/table/internal/column_type_inference.hpp"
#include "loglib/table/internal/timestamp_backfill.hpp"
#include "loglib/time/time_zone_context.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <exception>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace loglib
{

namespace
{

/** Room for any 64-bit integer in decimal, with its sign. */
constexpr std::size_t INTEGER_TEXT_CAPACITY = 24;

/** Room for a double in fixed notation with up to 99 digits after the point. Longer text uses the general formatter. */
constexpr std::size_t FIXED_DOUBLE_TEXT_CAPACITY = 400;

/** DEFAULT_PRINT_FORMAT with its length known at compile time, for the comparison that every integer cell makes. */
constexpr std::string_view PLAIN_PRINT_FORMAT = DEFAULT_PRINT_FORMAT;

/** The number of digits after the point when a print format is a fixed-precision one such as {:.2f}. */
std::optional<int> FixedPrecisionOf(std::string_view format) noexcept
{
    // Only {:.N} and {:.NN} followed by f are read; anything else goes to the general formatter.
    constexpr std::string_view PREFIX = "{:.";
    constexpr std::string_view SUFFIX = "f}";
    constexpr std::size_t MAX_PRECISION_DIGITS = 2;
    constexpr int DECIMAL_BASE = 10;
    if (format.size() <= PREFIX.size() + SUFFIX.size() || !format.starts_with(PREFIX) || !format.ends_with(SUFFIX))
    {
        return std::nullopt;
    }
    const std::string_view digits = format.substr(PREFIX.size(), format.size() - PREFIX.size() - SUFFIX.size());
    if (digits.size() > MAX_PRECISION_DIGITS)
    {
        return std::nullopt;
    }
    int precision = 0;
    for (const char digit : digits)
    {
        if (digit < '0' || digit > '9')
        {
            return std::nullopt;
        }
        precision = (precision * DECIMAL_BASE) + (digit - '0');
    }
    return precision;
}

/** Appends a value with a runtime print format. A format that the value does not accept gives its plain text. */
template <typename Value>
void AppendWithFmt(std::string &out, std::size_t start, const std::string &format, const Value &value)
{
    try
    {
        fmt::vformat_to(std::back_inserter(out), format, fmt::make_format_args(value));
    }
    catch (const fmt::format_error &)
    {
        out.resize(start);
        fmt::format_to(std::back_inserter(out), "{}", value);
    }
}

/**
 * Appends the text of a value, formatted with a column's print format and the display zone. It does not throw for a
 * print format that the value does not accept: a time then gets the default time format, and any other value its plain
 * text.
 */
void AppendFormattedValue(
    std::string &out, const TimeZoneContext &zone, const std::string &format, const LogValue &value
)
{
    const std::size_t start = out.size();
    std::visit(
        [&](const auto &arg) {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, std::string> || std::is_same_v<T, std::string_view>)
            {
                out.append(arg);
            }
            else if constexpr (std::is_same_v<T, int64_t> || std::is_same_v<T, uint64_t>)
            {
                if (format == PLAIN_PRINT_FORMAT)
                {
                    std::array<char, INTEGER_TEXT_CAPACITY> digits{};
                    const auto result = std::to_chars(digits.data(), digits.data() + digits.size(), arg);
                    out.append(digits.data(), result.ptr);
                    return;
                }
                AppendWithFmt(out, start, format, arg);
            }
            else if constexpr (std::is_same_v<T, double>)
            {
                if (const std::optional<int> precision = FixedPrecisionOf(format);
                    precision.has_value() && std::isfinite(arg))
                {
                    std::array<char, FIXED_DOUBLE_TEXT_CAPACITY> digits{};
                    const auto result = std::to_chars(
                        digits.data(), digits.data() + digits.size(), arg, std::chars_format::fixed, *precision
                    );
                    if (result.ec == std::errc{})
                    {
                        out.append(digits.data(), result.ptr);
                        return;
                    }
                }
                AppendWithFmt(out, start, format, arg);
            }
            else if constexpr (std::is_same_v<T, bool>)
            {
                AppendWithFmt(out, start, format, arg);
            }
            else if constexpr (std::is_same_v<T, TimeStamp>)
            {
                try
                {
                    zone.AppendFormatted(out, arg, format);
                }
                catch (const std::exception &)
                {
                    zone.AppendFormatted(out, arg, DEFAULT_TIME_PRINT_FORMAT);
                }
            }
            else if constexpr (std::is_same_v<T, std::monostate>)
            {
            }
            else
            {
                static_assert(std::is_same_v<T, void>, "non-exhaustive visitor!");
            }
        },
        value
    );
}

/**
 * The text of a value: a string as it is, any other value formatted into buffer, and nothing for an empty value. It is
 * apart from TextAt to keep the formatting out of the short path of the string cells, which text filters read once per
 * row.
 */
std::optional<std::string_view> TextOfValue(
    const LogValue &value, const TimeZoneContext &zone, const std::string &format, std::string &buffer
)
{
    if (std::holds_alternative<std::monostate>(value))
    {
        return std::nullopt;
    }
    if (const auto *text = std::get_if<std::string_view>(&value); text != nullptr)
    {
        return *text;
    }
    buffer.clear();
    AppendFormattedValue(buffer, zone, format, value);
    return buffer;
}

} // namespace

LogTable::LogTable()
    : mInference(std::make_unique<internal::ColumnTypeInference>())
{
}

LogTable::LogTable(ColumnLayout layout)
    : mLayout(std::move(layout)), mInference(std::make_unique<internal::ColumnTypeInference>())
{
}

LogTable::LogTable(LogTable &&other) noexcept = default;

LogTable &LogTable::operator=(LogTable &&other) noexcept = default;

LogTable::~LogTable() = default;

void LogTable::Reset()
{
    mData = LogData{};
    mTableConvertedTimeKeys.clear();
    mInference->Reset();
    mInference->Refresh(mData, mLayout);
    RefreshColumnKeyIds();
}

void LogTable::SetLayout(ColumnLayout layout)
{
    mLayout = std::move(layout);
    mInference->Refresh(mData, mLayout);
    RefreshColumnKeyIds();
}

void LogTable::AddSource(std::unique_ptr<LineSource> source)
{
    assert(source != nullptr);
    if (source == nullptr)
    {
        return;
    }
    if (!mData.Sources().empty())
    {
        mData.AddSource(std::move(source));
        return;
    }

    mInference->Reset();
    mReferenceTime = mTimeSettings.sourceTime.Now();
    std::vector<LogLine> noLines;
    mData = LogData(std::move(source), std::move(noLines), KeyIndex{});
    mTableConvertedTimeKeys.clear();
    mInference->Refresh(mData, mLayout);
    RefreshColumnKeyIds();
}

namespace
{

bool IsEnumLike(ColumnType type) noexcept
{
    return type == ColumnType::Enumeration || type == ColumnType::Level;
}

/** An event about one enumeration column. */
ColumnEvent EnumEvent(ColumnEvent::Kind kind, size_t column)
{
    return {.kind = kind, .firstColumn = column, .lastColumn = column};
}

/** Widens an inclusive column range, which may still be empty, to cover first to last. */
void WidenRange(std::optional<std::pair<size_t, size_t>> &range, size_t first, size_t last) noexcept
{
    if (!range.has_value())
    {
        range.emplace(first, last);
        return;
    }
    range->first = std::min(range->first, first);
    range->second = std::max(range->second, last);
}

/**
 * True if the Level column at columnIndex should move to CANONICAL_LEVEL_COLUMN_INDEX. False if the index is out of
 * range, the column is already there, there is only one column, or another Level column holds that place. The first
 * Level column keeps the slot when a log has more than one level key, such as level and severity, so handling several
 * of them in turn does not swap the occupant each time.
 */
bool ShouldMoveToLevelSlot(const std::vector<ColumnType> &types, size_t columnIndex) noexcept
{
    if (columnIndex >= types.size() || types.size() < 2 || columnIndex == CANONICAL_LEVEL_COLUMN_INDEX)
    {
        return false;
    }
    return CANONICAL_LEVEL_COLUMN_INDEX >= types.size() || types[CANONICAL_LEVEL_COLUMN_INDEX] != ColumnType::Level;
}

/**
 * Where the column at index, which is still waiting for its own move, sits after the move. Columns only move left,
 * apart from a Level column going from slot 0 to slot 1, and then no other waiting column is at slot 1.
 */
size_t IndexAfterMove(const ColumnMove &move, size_t index) noexcept
{
    return index >= move.to && index < move.from ? index + 1 : index;
}

/**
 * Resolves the moves that bring the time columns to the front and then the Level columns to the level slot. The columns
 * are given by their index in columns. Each move is applied to a copy of the column order, so the Level rule and the
 * later moves see the columns where the earlier moves put them.
 */
std::vector<ColumnMove> ResolveColumnMoves(
    const std::vector<Column> &columns, std::vector<size_t> timeColumns, const std::vector<size_t> &levelColumns
)
{
    std::vector<ColumnMove> moves;
    const size_t timeCount = timeColumns.size();
    std::vector<size_t> pending = std::move(timeColumns);
    pending.insert(pending.end(), levelColumns.begin(), levelColumns.end());
    if (pending.empty())
    {
        return moves;
    }

    std::vector<ColumnType> types;
    types.reserve(columns.size());
    for (const Column &column : columns)
    {
        types.push_back(column.type);
    }

    for (size_t i = 0; i < pending.size(); ++i)
    {
        const size_t from = pending[i];
        const bool toFront = i < timeCount;
        if (toFront ? from == 0 || from >= types.size() : !ShouldMoveToLevelSlot(types, from))
        {
            continue;
        }
        const ColumnMove move{.from = from, .to = toFront ? 0 : CANONICAL_LEVEL_COLUMN_INDEX};
        const ColumnType moved = types[move.from];
        types.erase(types.begin() + static_cast<std::ptrdiff_t>(move.from));
        types.insert(types.begin() + static_cast<std::ptrdiff_t>(move.to), moved);
        for (size_t next = i + 1; next < pending.size(); ++next)
        {
            pending[next] = IndexAfterMove(move, pending[next]);
        }
        moves.push_back(move);
    }
    return moves;
}

} // namespace

struct LogTable::BatchInProgress
{
    /** The batch being appended. AppendRows takes its rows. */
    RowBatch batch;
    size_t oldColumnCount = 0;
    size_t oldRowCount = 0;
    /** Inclusive range of the columns whose existing rows were converted or encoded again. */
    std::optional<std::pair<size_t, size_t>> rewrittenColumns;
    internal::ColumnTypeInference::Changes changes;
};

LogTable::AppendBatchResult LogTable::AppendBatch(RowBatch batch)
{
    // A table with a stream is live, also when the stream follows a loaded file as its tail.
    if (!mData.StreamSources().empty())
    {
        mReferenceTime = mTimeSettings.sourceTime.Now();
    }

    AppendBatchResult result;
    result.errors = std::move(batch.errors);
    batch.errors.clear();

    BatchInProgress progress{
        .batch = std::move(batch),
        .oldColumnCount = mLayout.Columns().size(),
        .oldRowCount = mData.Lines().size(),
    };

    SnapshotEnumColumns();
    AddColumnsForNewKeys(progress.batch.newKeys);
    AppendRows(progress);
    ConvertTimeColumns(progress);
    InferColumnTypes(progress);

    result.rowsAdded = mData.Lines().size() - progress.oldRowCount;
    result.columnsAdded = mLayout.Columns().size() - progress.oldColumnCount;
    for (ParseError &error : progress.changes.errors)
    {
        result.errors.push_back(std::move(error));
    }

    BuildColumnEvents(progress, result);
    PlanColumnMoves(progress, result);
    return result;
}

void LogTable::SnapshotEnumColumns()
{
    // Only Enumeration and Level columns with a dictionary are recorded, so a table without them pays one pass over the
    // column types.
    mEnumSnapshot.clear();
    {
        const auto &columnsBefore = mLayout.Columns();
        for (size_t columnIndex = 0; columnIndex < columnsBefore.size(); ++columnIndex)
        {
            const Column &column = columnsBefore[columnIndex];
            if (!IsEnumLike(column.type))
            {
                continue;
            }
            // The cached ids give the same key as CanonicalKeyOf without hashing the key names on every batch.
            KeyId key = INVALID_KEY_ID;
            if (columnIndex < mColumnKeyIds.size())
            {
                for (const KeyId id : mColumnKeyIds[columnIndex])
                {
                    if (id != INVALID_KEY_ID)
                    {
                        key = id;
                        break;
                    }
                }
            }
            if (key == INVALID_KEY_ID)
            {
                continue;
            }
            const EnumDictionary *dictionary = mData.EnumDictionaries().Find(key);
            if (dictionary == nullptr)
            {
                continue;
            }
            mEnumSnapshot.push_back({
                .key = key,
                .dictionary = dictionary,
                .column = columnIndex,
                .sizeBefore = dictionary->Size(),
                .typeBefore = column.type,
            });
        }
    }
}

void LogTable::AddColumnsForNewKeys(const std::vector<std::string> &newKeys)
{
    if (!newKeys.empty())
    {
        mLayout.AppendKeys(newKeys);
    }
}

void LogTable::AppendRows(BatchInProgress &progress)
{
    RowBatch &batch = progress.batch;
    if (!batch.lines.empty() || !batch.localLineOffsets.empty() || !batch.multiLineSpans.empty())
    {
        mData.AppendBatch(std::move(batch.lines), batch.localLineOffsets, batch.multiLineSpans);
    }

    if (!batch.newKeys.empty())
    {
        RefreshColumnKeyIdsForKeys(batch.newKeys);
    }
}

void LogTable::ConvertTimeColumns(BatchInProgress &progress)
{
    const auto &columns = mLayout.Columns();
    for (size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex)
    {
        const auto &column = columns[columnIndex];
        if (column.type != ColumnType::Time)
        {
            continue;
        }

        bool parserConverted = false;
        bool firstObservation = false;
        bool needsSliceBackfill = false;
        // AppendRows has refreshed the ids for the keys that are new in this batch. A table without a source has none.
        if (columnIndex >= mColumnKeyIds.size())
        {
            break;
        }
        const std::vector<KeyId> &columnKeyIds = mColumnKeyIds[columnIndex];
        for (const KeyId id : columnKeyIds)
        {
            if (id == INVALID_KEY_ID)
            {
                continue;
            }
            if (std::ranges::contains(progress.batch.convertedTimeKeys, id))
            {
                parserConverted = true;
                continue;
            }
            if (mTableConvertedTimeKeys.contains(id))
            {
                needsSliceBackfill = true;
            }
            else
            {
                firstObservation = true;
            }
        }

        if (parserConverted)
        {
            continue;
        }

        if (firstObservation)
        {
            internal::BackfillTimestampColumn(
                columnKeyIds, column, std::span<LogLine>(mData.Lines()), mTimeSettings.sourceTime.zone, mReferenceTime
            );
            for (const KeyId id : columnKeyIds)
            {
                if (id != INVALID_KEY_ID)
                {
                    mTableConvertedTimeKeys.insert(id);
                }
            }
            WidenRange(progress.rewrittenColumns, columnIndex, columnIndex);
        }
        else if (needsSliceBackfill && progress.oldRowCount < mData.Lines().size())
        {
            const std::span<LogLine> slice(
                mData.Lines().data() + progress.oldRowCount, mData.Lines().size() - progress.oldRowCount
            );
            internal::BackfillTimestampColumn(
                columnKeyIds, column, slice, mTimeSettings.sourceTime.zone, mReferenceTime
            );
        }
    }
}

void LogTable::InferColumnTypes(BatchInProgress &progress)
{
    const size_t keyCount = mData.Keys().Size();
    progress.changes = mInference->ObserveNewRows(mData, mLayout, mColumnKeyIds, progress.oldRowCount);
    // Promoting a column interns those of its keys that no row has had yet, and the changes may name one of them.
    if (mData.Keys().Size() != keyCount)
    {
        RefreshColumnKeyIds();
    }
    if (const auto &rewritten = progress.changes.rewrittenColumns; rewritten.has_value())
    {
        WidenRange(progress.rewrittenColumns, rewritten->first, rewritten->second);
    }
}

void LogTable::BuildColumnEvents(BatchInProgress &progress, AppendBatchResult &result) const
{
    const auto &columnsAfter = mLayout.Columns();

    // An erased dictionary is always recorded in the demoted keys.
    const bool anyDemotion = !progress.changes.demoted.empty();

    const auto takeLevelValues = [&progress](KeyId key, ColumnEvent &event) {
        auto &recorded = progress.changes.levelValuesBeforeDemotion;
        if (const auto values = std::ranges::find(recorded, key, &std::pair<KeyId, internal::LevelValueMap>::first);
            values != recorded.end())
        {
            event.levelValuesBeforeDemotion = std::move(values->second);
        }
    };

    // Columns that were enumerations before the batch, in index order. Dictionaries stay at their address until they
    // are erased, so the recorded pointer is looked up again only when the batch demoted a column.
    std::vector<size_t> demotedColumns;
    for (const EnumColumnSnapshot &entry : mEnumSnapshot)
    {
        const EnumDictionary *dictionary = anyDemotion ? mData.EnumDictionaries().Find(entry.key) : entry.dictionary;
        if (dictionary == nullptr)
        {
            ColumnEvent event = EnumEvent(ColumnEvent::Kind::EnumDemoted, entry.column);
            if (entry.typeBefore == ColumnType::Level)
            {
                takeLevelValues(entry.key, event);
            }
            demotedColumns.push_back(entry.column);
            result.events.push_back(std::move(event));
            continue;
        }
        const ColumnType typeAfter =
            entry.column < columnsAfter.size() ? columnsAfter[entry.column].type : entry.typeBefore;
        if (entry.typeBefore == ColumnType::Enumeration && typeAfter == ColumnType::Level)
        {
            result.events.push_back(EnumEvent(ColumnEvent::Kind::EnumPromoted, entry.column));
        }
        else if (entry.typeBefore == ColumnType::Level && typeAfter == ColumnType::Enumeration)
        {
            ColumnEvent event = EnumEvent(ColumnEvent::Kind::EnumDemoted, entry.column);
            takeLevelValues(entry.key, event);
            result.events.push_back(std::move(event));
        }
        else if (dictionary->Size() != entry.sizeBefore)
        {
            result.events.push_back(EnumEvent(ColumnEvent::Kind::EnumGrew, entry.column));
        }
    }

    // A column that was promoted and demoted within the batch is invisible to the snapshot.
    for (const KeyId key : progress.changes.demoted)
    {
        const std::optional<size_t> columnIndex = FindColumnIndexByKey(key);
        if (!columnIndex.has_value() || std::ranges::contains(demotedColumns, *columnIndex))
        {
            continue;
        }
        demotedColumns.push_back(*columnIndex);
        result.events.push_back(EnumEvent(ColumnEvent::Kind::EnumDemoted, *columnIndex));
    }

    if (!progress.rewrittenColumns.has_value() || mData.Lines().empty())
    {
        return;
    }
    const auto [firstRewritten, lastRewritten] = *progress.rewrittenColumns;
    result.events.push_back(
        {.kind = ColumnEvent::Kind::RowsRewritten, .firstColumn = firstRewritten, .lastColumn = lastRewritten}
    );

    // Columns the rewriting turned into enumerations. A column that was already one is covered by the events above.
    for (size_t columnIndex = firstRewritten; columnIndex <= lastRewritten && columnIndex < columnsAfter.size();
         ++columnIndex)
    {
        if (!IsEnumLike(columnsAfter[columnIndex].type) ||
            std::ranges::any_of(mEnumSnapshot, [columnIndex](const EnumColumnSnapshot &entry) {
                return entry.column == columnIndex;
            }))
        {
            continue;
        }
        result.events.push_back(EnumEvent(ColumnEvent::Kind::EnumPromoted, columnIndex));
    }
}

void LogTable::PlanColumnMoves(const BatchInProgress &progress, AppendBatchResult &result) const
{
    const auto &columns = mLayout.Columns();
    std::vector<size_t> timeColumns;
    for (size_t columnIndex = std::max<size_t>(progress.oldColumnCount, 1); columnIndex < columns.size(); ++columnIndex)
    {
        const Column &column = columns[columnIndex];
        if (column.type == ColumnType::Time && !column.keys.empty())
        {
            timeColumns.push_back(columnIndex);
        }
    }
    result.columnMoves =
        ResolveColumnMoves(columns, std::move(timeColumns), FindColumnIndicesByKeys(progress.changes.newLevelColumns));
}

LogTable::AppendBatchPreview LogTable::PreviewAppend(const RowBatch &batch) const
{
    AppendBatchPreview preview;
    preview.newRowCount = mData.Lines().size() + batch.lines.size();
    preview.newColumnCount = mLayout.Columns().size() + mLayout.CountAppendableKeys(batch.newKeys);
    return preview;
}

void LogTable::MoveColumn(size_t srcIndex, size_t destIndex)
{
    if (srcIndex == destIndex || srcIndex >= mColumnKeyIds.size() || destIndex >= mColumnKeyIds.size())
    {
        return;
    }
    mLayout.MoveColumn(srcIndex, destIndex);
    internal::MoveColumnKeyIds(mColumnKeyIds, srcIndex, destIndex);
}

std::string LogTable::ColumnHeader(size_t column) const
{
    return mLayout.Columns()[column].header;
}

size_t LogTable::ColumnCount() const
{
    return mLayout.Columns().size();
}

template <typename Accept>
void LogTable::VisitPresentCells(
    size_t row, size_t column, const Accept &accept
) const noexcept(std::is_nothrow_invocable_v<const Accept &, const LogLine &, KeyId, const CompactLogValue &>)
{
    if (column >= mColumnKeyIds.size() || row >= mData.Lines().size())
    {
        return;
    }
    const LogLine &line = mData.Lines()[row];
    for (const KeyId key : mColumnKeyIds[column])
    {
        if (key == INVALID_KEY_ID)
        {
            continue;
        }
        const CompactLogValue *slot = line.FindCompact(key);
        if (slot != nullptr && slot->tag != CompactTag::Monostate && accept(line, key, *slot))
        {
            return;
        }
    }
}

LogValue LogTable::ValueAt(size_t row, size_t column) const
{
    LogValue value{std::monostate{}};
    VisitPresentCells(row, column, [&value](const LogLine &line, KeyId key, const CompactLogValue &slot) {
        value = slot.ToLogValue(line.Source(), line.LineId(), key);
        return !std::holds_alternative<std::monostate>(value);
    });
    return value;
}

const CompactLogValue *LogTable::FindCell(size_t row, size_t column) const noexcept
{
    const CompactLogValue *cell = nullptr;
    VisitPresentCells(row, column, [&cell](const LogLine &, KeyId, const CompactLogValue &slot) noexcept {
        cell = &slot;
        return true;
    });
    return cell;
}

std::string LogTable::FormattedValueAt(size_t row, size_t column) const
{
    std::string text;
    VisitPresentCells(row, column, [&](const LogLine &line, KeyId key, const CompactLogValue &slot) {
        const LogValue value = slot.ToLogValue(line.Source(), line.LineId(), key);
        if (std::holds_alternative<std::monostate>(value))
        {
            return false;
        }
        AppendFormattedValue(text, mTimeSettings.displayZone, mLayout.Columns().at(column).printFormat, value);
        return true;
    });
    return text;
}

std::string_view LogTable::TextAt(size_t row, size_t column, std::string &buffer) const
{
    std::string_view text;
    VisitPresentCells(row, column, [&](const LogLine &line, KeyId key, const CompactLogValue &slot) {
        if (slot.tag == CompactTag::Slice || slot.tag == CompactTag::OwnedString)
        {
            const std::optional<std::string_view> bytes = line.PeekStringView(slot);
            if (slot.tag == CompactTag::Slice)
            {
                if (!bytes.has_value())
                {
                    return false;
                }
                text = *bytes;
                return true;
            }
            // An owned string without a source reads as an empty cell, as ValueAt gives it.
            if (bytes.has_value())
            {
                // Stream bytes can be evicted later, so the caller gets a copy in its own buffer.
                buffer.assign(*bytes);
                text = buffer;
            }
            return true;
        }
        const std::optional<std::string_view> formatted = TextOfValue(
            slot.ToLogValue(line.Source(), line.LineId(), key),
            mTimeSettings.displayZone,
            mLayout.Columns()[column].printFormat,
            buffer
        );
        text = formatted.value_or(std::string_view{});
        return formatted.has_value();
    });
    return text;
}

size_t LogTable::RowCount() const
{
    return mData.Lines().size();
}

const LogData &LogTable::Data() const noexcept
{
    return mData;
}

LogTable::StreamReadScope::~StreamReadScope()
{
    while (!mBatches.empty())
    {
        mBatches.pop_back();
    }
}

LogTable::StreamReadScope LogTable::LockStreamsForReading() const
{
    StreamReadScope scope;
    for (const StreamLineSource *stream : mData.StreamSources())
    {
        scope.mBatches.push_back(std::make_unique<StreamLineSource::ReadBatch>(stream));
    }
    return scope;
}

void LogTable::EvictPrefixRows(size_t count)
{
    if (count == 0)
    {
        return;
    }
    const auto lines = mData.Lines();
    const size_t evicted = std::min(count, lines.size());
    const std::vector<StreamLineSource *> &streams = mData.StreamSources();

    // Only streams keep lines in memory and evict them; a file keeps its mapping for as long as it lives. Line ids are
    // per source, so each stream is trimmed by its own rows: a surviving row may belong to a different source than the
    // evicted ones. A stream numbers its lines from one, so zero means that no row of it is evicted. The search is a
    // plain loop because it runs for every evicted row over a list that nearly always holds one stream.
    std::vector<size_t> lastEvicted(streams.size(), 0);
    if (!streams.empty())
    {
        for (size_t row = 0; row < evicted; ++row)
        {
            const LineSource *source = lines[row].Source();
            for (size_t i = 0; i < streams.size(); ++i)
            {
                if (streams[i] == source)
                {
                    lastEvicted[i] = std::max(lastEvicted[i], lines[row].LineId());
                    break;
                }
            }
        }
    }

    mData.EvictPrefix(evicted);
    for (size_t i = 0; i < streams.size(); ++i)
    {
        if (lastEvicted[i] != 0)
        {
            streams[i]->EvictBefore(lastEvicted[i] + 1);
        }
    }
}

KeyIndex &LogTable::Keys()
{
    return mData.Keys();
}

const KeyIndex &LogTable::Keys() const
{
    return mData.Keys();
}

void LogTable::SetTimeSettings(TableTimeSettings settings)
{
    mTimeSettings = std::move(settings);
    if (mData.Sources().empty())
    {
        // A loaded file keeps the reference time it was converted with.
        mReferenceTime = mTimeSettings.sourceTime.Now();
    }
}

const TableTimeSettings &LogTable::TimeSettings() const noexcept
{
    return mTimeSettings;
}

std::chrono::system_clock::time_point LogTable::CurrentReferenceTime() const noexcept
{
    return mReferenceTime;
}

const ColumnLayout &LogTable::Layout() const
{
    return mLayout;
}

void LogTable::SetColumnHeader(size_t columnIndex, std::string header)
{
    mLayout.SetColumnHeader(columnIndex, std::move(header));
}

void LogTable::SetColumnVisible(size_t columnIndex, bool visible)
{
    mLayout.SetColumnVisible(columnIndex, visible);
}

std::vector<std::string> LogTable::TakeLayoutWarnings()
{
    return mLayout.TakeWarnings();
}

void LogTable::RefreshColumnKeyIds()
{
    internal::RefreshColumnKeyIds(mColumnKeyIds, mLayout, mData.Keys());
}

void LogTable::RefreshColumnKeyIdsForKeys(const std::vector<std::string> &newKeys)
{
    internal::RefreshColumnKeyIdsForKeys(mColumnKeyIds, mLayout, mData.Keys(), newKeys);
}

const EnumDictionaryRegistry &LogTable::EnumDictionaries() const noexcept
{
    return mData.EnumDictionaries();
}

void LogTable::SetEnumValueCap(uint16_t cap) noexcept
{
    mInference->SetValueCap(cap);
}

std::optional<EnumValueId> LogTable::EnumValueIdAt(size_t row, size_t column) const noexcept
{
    std::optional<EnumValueId> id;
    VisitPresentCells(row, column, [&id](const LogLine &, KeyId, const CompactLogValue &slot) noexcept {
        if (slot.tag != CompactTag::DictRef)
        {
            return false;
        }
        id = static_cast<EnumValueId>(static_cast<uint16_t>(slot.payload));
        return true;
    });
    return id;
}

LogTable::EnumColumnLookup LogTable::ResolveEnumColumn(size_t columnIndex) const noexcept
{
    const auto &columns = mLayout.Columns();
    if (columnIndex >= columns.size())
    {
        return {};
    }
    const auto &column = columns[columnIndex];
    if (column.keys.empty())
    {
        return {};
    }
    const KeyId canonicalKey = Keys().Find(column.keys.front());
    if (canonicalKey == INVALID_KEY_ID)
    {
        return {};
    }
    return {.canonicalKey = canonicalKey, .dictionary = mData.EnumDictionaries().Find(canonicalKey)};
}

ColumnTypeHealth LogTable::ComputeColumnTypeHealth(size_t columnIndex) const
{
    const auto &columns = mLayout.Columns();
    if (columnIndex >= columns.size())
    {
        return {};
    }
    return loglib::ComputeColumnTypeHealth(mData.Lines(), mData.Keys(), columns[columnIndex]);
}

std::vector<ColumnTypeHealth> LogTable::ComputeAllColumnTypeHealth() const
{
    return loglib::ComputeColumnTypeHealth(mData.Lines(), mData.Keys(), std::span<const Column>(mLayout.Columns()));
}

bool LogTable::IsAwaitingDetection(size_t columnIndex) const noexcept
{
    const auto &columns = mLayout.Columns();
    if (columnIndex >= columns.size())
    {
        return false;
    }
    return mInference->IsAwaitingDetection(mData.Keys(), columns[columnIndex]);
}

LogTable::FinishTypeDetectionResult LogTable::FinishTypeDetection()
{
    FinishTypeDetectionResult result;

    std::vector<ColumnType> typesBefore;
    {
        const auto &columnsBefore = mLayout.Columns();
        typesBefore.reserve(columnsBefore.size());
        for (const Column &column : columnsBefore)
        {
            typesBefore.push_back(column.type);
        }
    }

    internal::ColumnTypeInference::Changes changes = mInference->Finish(mData, mLayout);
    // Promoting a column interns its keys, as in InferColumnTypes.
    RefreshColumnKeyIds();
    result.errors = std::move(changes.errors);

    const auto &columnsAfter = mLayout.Columns();
    for (size_t columnIndex = 0; columnIndex < typesBefore.size() && columnIndex < columnsAfter.size(); ++columnIndex)
    {
        const ColumnType before = typesBefore[columnIndex];
        const ColumnType after = columnsAfter[columnIndex].type;
        if ((!IsEnumLike(before) && IsEnumLike(after)) ||
            (before == ColumnType::Enumeration && after == ColumnType::Level))
        {
            result.events.push_back(EnumEvent(ColumnEvent::Kind::EnumPromoted, columnIndex));
        }
        else if (IsEnumLike(before) && !IsEnumLike(after))
        {
            ColumnEvent event = EnumEvent(ColumnEvent::Kind::EnumDemoted, columnIndex);
            if (before == ColumnType::Level)
            {
                const KeyId key = internal::CanonicalKeyOf(mData.Keys(), columnsAfter[columnIndex]);
                if (const auto values = std::ranges::find(
                        changes.levelValuesBeforeDemotion, key, &std::pair<KeyId, internal::LevelValueMap>::first
                    );
                    values != changes.levelValuesBeforeDemotion.end())
                {
                    event.levelValuesBeforeDemotion = std::move(values->second);
                }
            }
            result.events.push_back(std::move(event));
        }
    }
    result.columnMoves = ResolveColumnMoves(columnsAfter, {}, FindColumnIndicesByKeys(changes.newLevelColumns));
    return result;
}

ColumnType LogTable::SetColumnType(size_t columnIndex, ColumnType type, bool autoDetect)
{
    if (columnIndex >= mLayout.Columns().size())
    {
        return ColumnType::Any;
    }
    const ColumnType previousType = mLayout.Columns()[columnIndex].type;
    mLayout.SetColumnType(columnIndex, type);
    mLayout.SetColumnAutoDetect(columnIndex, autoDetect);
    ConvertColumn(columnIndex, previousType);
    if (type == ColumnType::Any && autoDetect)
    {
        mInference->Redetect(mData, mLayout, mColumnKeyIds, columnIndex);
        RefreshColumnKeyIds();
    }
    return mLayout.Columns()[columnIndex].type;
}

void LogTable::ConvertColumn(size_t columnIndex, ColumnType previousType)
{
    if (columnIndex >= mLayout.Columns().size())
    {
        return;
    }
    RefreshColumnKeyIds();
    // For a Time column this drops the dictionary, whose encoded cells hold no text to convert.
    mInference->ApplyUserType(mData, mLayout, columnIndex, previousType);
    // An enumeration column interns its keys.
    RefreshColumnKeyIds();

    const Column &column = mLayout.Columns()[columnIndex];
    if (column.type == ColumnType::Time)
    {
        // The print format of any other type is an fmt format, which a time format would print as literal text.
        if (column.printFormat.empty() || previousType != ColumnType::Time)
        {
            mLayout.SetColumnPrintFormat(columnIndex, DEFAULT_TIME_PRINT_FORMAT);
        }
        if (mLayout.Columns()[columnIndex].parseFormats.empty())
        {
            mLayout.SetColumnParseFormats(columnIndex, DefaultTimeParseFormats());
        }
        internal::BackfillTimestampColumn(
            mColumnKeyIds[columnIndex],
            mLayout.Columns()[columnIndex],
            std::span<LogLine>(mData.Lines()),
            mTimeSettings.sourceTime.zone,
            mReferenceTime
        );
    }
    else if (
        previousType == ColumnType::Time && column.type != ColumnType::Enumeration && column.type != ColumnType::Level
    )
    {
        mLayout.SetColumnPrintFormat(columnIndex, DEFAULT_PRINT_FORMAT);
        mLayout.SetColumnParseFormats(columnIndex, {});
    }
}

void LogTable::ApplyColumnMoves(std::span<const ColumnMove> moves)
{
    for (const ColumnMove &move : moves)
    {
        MoveColumn(move.from, move.to);
    }
}

std::vector<size_t> LogTable::FindColumnIndicesByKeys(std::span<const KeyId> keys) const
{
    std::vector<size_t> indices;
    for (const KeyId key : keys)
    {
        if (const std::optional<size_t> columnIndex = FindColumnIndexByKey(key); columnIndex.has_value())
        {
            indices.push_back(*columnIndex);
        }
    }
    return indices;
}

std::optional<size_t> LogTable::FindColumnIndexByKey(KeyId kid) const noexcept
{
    if (kid == INVALID_KEY_ID)
    {
        return std::nullopt;
    }
    for (size_t i = 0; i < mColumnKeyIds.size(); ++i)
    {
        if (std::ranges::contains(mColumnKeyIds[i], kid))
        {
            return i;
        }
    }
    return std::nullopt;
}

std::optional<LogLevel> LogTable::LevelAt(size_t row, size_t columnIndex) const noexcept
{
    const auto level = LevelOrUnknownAt(row, columnIndex);
    if (!level.has_value() || *level == LogLevel::Unknown)
    {
        return std::nullopt;
    }
    return level;
}

std::optional<LogLevel> LogTable::LevelOrUnknownAt(size_t row, size_t columnIndex) const noexcept
{
    const auto *ranks = mInference->LevelRanks(mData, mLayout, columnIndex);
    if (ranks == nullptr)
    {
        return std::nullopt;
    }
    const std::optional<EnumValueId> id = EnumValueIdAt(row, columnIndex);
    if (!id.has_value())
    {
        return std::nullopt;
    }
    if (static_cast<size_t>(*id) >= ranks->size())
    {
        return LogLevel::Unknown;
    }
    return (*ranks)[static_cast<size_t>(*id)];
}

const std::vector<LogLevel> *LogTable::LevelRankCache(size_t columnIndex) const noexcept
{
    return mInference->LevelRanks(mData, mLayout, columnIndex);
}

} // namespace loglib
