#include "loglib/table/internal/column_type_inference.hpp"

#include "loglib/config/column.hpp"
#include "loglib/config/column_layout.hpp"
#include "loglib/config/log_configuration.hpp"
#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/line_source.hpp"
#include "loglib/core/log_data.hpp"
#include "loglib/core/log_level.hpp"
#include "loglib/core/log_line.hpp"

#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib::internal
{

namespace
{

/**
 * Ranges shorter than this are encoded on the calling thread, where a parallel loop would cost more than it saves. It
 * is below the number of rows in a batch of a file, a few thousand, so that loading a file encodes in parallel.
 */
constexpr size_t ENCODE_PARALLEL_MIN_ROWS = 512;

/** Rows each task of the parallel lookup handles. */
constexpr size_t ENCODE_CHUNK_ROWS = 256;

/**
 * Encodes the value of one row in a column. findId turns the text into a value id. Returns false, with the row and the
 * counts untouched, when findId has no id for the text.
 */
template <typename FindId>
bool EncodeRow(LogLine &line, std::span<const KeyId> aliasKeys, EnumColumnHealth &counts, FindId findId)
{
    bool sawLong = false;
    bool sawWrongType = false;
    for (const KeyId id : aliasKeys)
    {
        CompactLogValue *slot = line.FindCompactMutable(id);
        if (slot == nullptr)
        {
            continue;
        }
        if (slot->tag == CompactTag::DictRef)
        {
            return true;
        }
        const auto bytes = line.PeekStringView(*slot);
        if (!bytes.has_value())
        {
            sawWrongType = true;
            continue;
        }
        if (bytes->size() > MAX_ENUM_CANDIDATE_LEN)
        {
            sawLong = true;
            continue;
        }
        const EnumValueId valueId = findId(*bytes);
        if (valueId == INVALID_ENUM_VALUE_ID)
        {
            return false;
        }
        *slot = CompactLogValue::MakeDictRef(valueId).WithKey(id);
        ++counts.totalSlots;
        return true;
    }
    if (sawLong)
    {
        ++counts.totalSlots;
        ++counts.longValueSlots;
    }
    else if (sawWrongType)
    {
        ++counts.totalSlots;
        ++counts.wrongTypeSlots;
    }
    return true;
}

/** What one task of the lookup found in one column. */
struct ChunkResult
{
    EnumColumnHealth counts;
    std::vector<size_t> newValueRows;
};

/** The dictionary of a column during the lookup, with the last answer. Runs of equal values are common. */
struct KnownValues
{
    const EnumDictionary *dictionary = nullptr;
    std::string_view lastBytes;
    EnumValueId lastId = INVALID_ENUM_VALUE_ID;

    EnumValueId Find(std::string_view bytes)
    {
        if (lastId == INVALID_ENUM_VALUE_ID || bytes != lastBytes)
        {
            lastId = dictionary->Find(bytes);
            lastBytes = bytes;
        }
        return lastId;
    }
};

} // namespace

void ColumnTypeInference::EncodeKnownValues(
    LogData &data, std::span<ColumnPass> columns, size_t rowBegin, size_t rowEnd
) const
{
    std::vector<KnownValues> knownValues;
    knownValues.reserve(columns.size());
    for (const ColumnPass &column : columns)
    {
        assert(!column.keys.empty());
        knownValues.push_back({.dictionary = &data.EnumDictionaries().GetOrInsert(column.keys.front(), mValueCap)});
    }

    const auto lines = data.Lines();
    rowEnd = std::min(rowEnd, lines.size());
    if (columns.empty() || rowBegin >= rowEnd)
    {
        return;
    }

    // Reading the dictionaries from several threads is safe while nobody writes them. The rows with new values are
    // encoded afterwards in row order, so the value ids are the same as when every row is encoded in order.
    const size_t rowCount = rowEnd - rowBegin;
    const size_t chunkRows = rowCount < ENCODE_PARALLEL_MIN_ROWS ? rowCount : ENCODE_CHUNK_ROWS;
    const size_t chunkCount = (rowCount + chunkRows - 1) / chunkRows;
    std::vector<ChunkResult> results(chunkCount * columns.size());
    const auto encodeChunk = [&](size_t chunk) {
        std::vector<KnownValues> known = knownValues;
        const std::span<ChunkResult> found = std::span(results).subspan(chunk * columns.size(), columns.size());
        const size_t chunkBegin = rowBegin + (chunk * chunkRows);
        const size_t chunkEnd = std::min(chunkBegin + chunkRows, rowEnd);
        for (size_t row = chunkBegin; row < chunkEnd; ++row)
        {
            for (size_t i = 0; i < columns.size(); ++i)
            {
                if (!EncodeRow(lines[row], columns[i].keys, found[i].counts, [&](std::string_view bytes) {
                        return known[i].Find(bytes);
                    }))
                {
                    found[i].newValueRows.push_back(row);
                }
            }
        }
    };
    if (chunkCount == 1)
    {
        encodeChunk(0);
    }
    else
    {
        oneapi::tbb::parallel_for(size_t{0}, chunkCount, encodeChunk);
    }

    for (size_t chunk = 0; chunk < chunkCount; ++chunk)
    {
        for (size_t i = 0; i < columns.size(); ++i)
        {
            const ChunkResult &found = results[(chunk * columns.size()) + i];
            columns[i].counts.Add(found.counts);
            columns[i].newValueRows.insert(
                columns[i].newValueRows.end(), found.newValueRows.begin(), found.newValueRows.end()
            );
        }
    }
}

bool ColumnTypeInference::EncodeNewValues(LogData &data, ColumnPass &column) const
{
    if (column.newValueRows.empty())
    {
        return true;
    }
    EnumDictionary &dictionary = data.EnumDictionaries().GetOrInsert(column.keys.front(), mValueCap);
    const auto lines = data.Lines();
    bool overflowed = false;
    for (const size_t row : column.newValueRows)
    {
        // After an overflow, later rows may still hold values the dictionary knows.
        if (!EncodeRow(lines[row], column.keys, column.counts, [&](std::string_view bytes) {
                return dictionary.Insert(bytes);
            }))
        {
            overflowed = true;
        }
    }
    return !overflowed;
}

bool ColumnTypeInference::EncodeColumnRange(
    LogData &data, std::span<const KeyId> aliasKeys, size_t rowBegin, size_t rowEnd, EnumColumnHealth &health
) const
{
    ColumnPass column;
    column.keys.assign(aliasKeys.begin(), aliasKeys.end());
    EncodeKnownValues(data, std::span(&column, 1), rowBegin, rowEnd);
    const bool complete = EncodeNewValues(data, column);
    health.Add(column.counts);
    return complete;
}

bool ColumnTypeInference::EncodeColumnRangeAsEnum(
    LogData &data, const Column &column, size_t rowBegin, size_t rowEnd, EnumColumnHealth &health
) const
{
    std::vector<KeyId> keyIds;
    keyIds.reserve(column.keys.size());
    for (const std::string &key : column.keys)
    {
        const KeyId id = data.Keys().Find(key);
        if (id != INVALID_KEY_ID)
        {
            keyIds.push_back(id);
        }
    }
    if (keyIds.empty())
    {
        return true;
    }
    return EncodeColumnRange(data, keyIds, rowBegin, rowEnd, health);
}

void ColumnTypeInference::PromoteColumnToEnum(LogData &data, ColumnLayout &layout, size_t columnIndex)
{
    assert(columnIndex < layout.Columns().size() && layout.Columns()[columnIndex].type == ColumnType::Any);

    const std::vector<std::string> columnKeys = layout.Columns()[columnIndex].keys;
    const std::string headerKey = layout.Columns()[columnIndex].header;

    layout.SetColumnType(columnIndex, ColumnType::Enumeration);
    KeyId canonicalKey = INVALID_KEY_ID;
    {
        std::optional<KeyId> canonical;
        for (const std::string &key : columnKeys)
        {
            const KeyId id = data.Keys().GetOrInsert(key);
            if (!canonical.has_value())
            {
                (void)data.EnumDictionaries().GetOrInsert(id, mValueCap);
                canonical = id;
            }
            else
            {
                if (!data.EnumDictionaries().Alias(*canonical, id))
                {
                    ReportAliasFailure(data.Keys(), *canonical, id, headerKey);
                }
            }
        }
        if (canonical.has_value())
        {
            canonicalKey = *canonical;
        }
    }

    EnumColumnHealth &health = mColumnHealth[canonicalKey];
    if (!EncodeColumnRangeAsEnum(data, layout.Columns()[columnIndex], 0U, data.Lines().size(), health))
    {
        DemoteColumnFromEnum(data, layout, columnIndex);
        return;
    }
    if (health.ShouldDemote(ENUM_HEALTH_TOLERANCE_RATIO, ENUM_HEALTH_MIN_SAMPLES))
    {
        DemoteColumnFromEnum(data, layout, columnIndex);
        return;
    }

    if (std::ranges::any_of(columnKeys, IsLevelKeyName))
    {
        MaybePromoteToLevel(data, layout, columnIndex);
    }
}

void ColumnTypeInference::DemoteColumnFromEnum(LogData &data, ColumnLayout &layout, size_t columnIndex)
{
    const Column &column = layout.Columns()[columnIndex];
    assert(column.type == ColumnType::Enumeration || column.type == ColumnType::Level);

    std::vector<KeyId> keyIds;
    keyIds.reserve(column.keys.size());
    for (const std::string &key : column.keys)
    {
        const KeyId id = data.Keys().Find(key);
        if (id != INVALID_KEY_ID)
        {
            keyIds.push_back(id);
        }
    }

    if (!keyIds.empty())
    {
        mChanges.demoted.push_back(keyIds.front());
    }

    const auto lines = data.Lines();

    if (!keyIds.empty())
    {
        const EnumDictionary *dict = data.EnumDictionaries().Find(keyIds.front());
        if (column.type == ColumnType::Level && dict != nullptr)
        {
            if (const auto ranksIt = mLevelRankCache.find(keyIds.front()); ranksIt != mLevelRankCache.end())
            {
                LevelValueMap values;
                const std::vector<LogLevel> &ranks = ranksIt->second;
                const size_t known = std::min<size_t>(ranks.size(), dict->Size());
                for (size_t valueId = 0; valueId < known; ++valueId)
                {
                    if (ranks[valueId] != LogLevel::Unknown)
                    {
                        values[ranks[valueId]].emplace_back(dict->Resolve(static_cast<EnumValueId>(valueId)));
                    }
                }
                if (!values.empty())
                {
                    auto &recorded = mChanges.levelValuesBeforeDemotion;
                    const auto entry =
                        std::ranges::find(recorded, keyIds.front(), &std::pair<KeyId, LevelValueMap>::first);
                    if (entry == recorded.end())
                    {
                        recorded.emplace_back(keyIds.front(), std::move(values));
                    }
                    else
                    {
                        entry->second = std::move(values);
                    }
                }
            }
        }
        for (auto &line : lines)
        {
            LineSource *source = line.Source();
            const size_t lineId = line.LineId();
            for (const KeyId id : keyIds)
            {
                CompactLogValue *slot = line.FindCompactMutable(id);
                if (slot == nullptr || slot->tag != CompactTag::DictRef)
                {
                    continue;
                }
                std::string_view bytes;
                if (dict != nullptr)
                {
                    bytes = dict->Resolve(static_cast<EnumValueId>(slot->payload));
                }
                const uint64_t offset = source->AppendOwnedBytes(lineId, bytes);
                *slot = CompactLogValue::MakeOwnedString(offset, static_cast<uint32_t>(bytes.size())).WithKey(id);
            }
        }
        data.EnumDictionaries().Erase(keyIds.front());
    }

    layout.SetColumnType(columnIndex, ColumnType::String);

    if (!keyIds.empty())
    {
        mColumnHealth.erase(keyIds.front());
        mLevelRankCache.erase(keyIds.front());
    }
}

} // namespace loglib::internal
