#include "loglib/table/internal/enum_inference.hpp"

#include "loglib/config/column_layout.hpp"
#include "loglib/config/log_configuration.hpp"
#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/line_source.hpp"
#include "loglib/core/log_data.hpp"
#include "loglib/core/log_line.hpp"

#include <fmt/format.h>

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

/** Feeds the value a row holds under the first present key in keys into tracker. */
void ObserveRow(EnumCandidateTracker &tracker, const LogLine &line, const std::vector<KeyId> &keys)
{
    const CompactLogValue *slot = nullptr;
    for (const KeyId id : keys)
    {
        slot = line.FindCompact(id);
        if (slot != nullptr)
        {
            break;
        }
    }
    ++tracker.rowsObserved;
    if (slot == nullptr)
    {
        return;
    }
    ++tracker.presenceCount;
    if (const std::optional<std::string_view> bytes = line.PeekStringView(*slot); bytes.has_value())
    {
        tracker.Observe(*bytes);
    }
    else if (slot->tag == CompactTag::Int64)
    {
        ++tracker.intObservations;
    }
    else if (slot->tag == CompactTag::Uint64)
    {
        ++tracker.uintObservations;
    }
    else if (slot->tag == CompactTag::Double)
    {
        ++tracker.doubleObservations;
    }
    else if (slot->tag == CompactTag::Bool)
    {
        ++tracker.boolObservations;
    }
}

/** Whether a finished column's values repeat enough to be an enumeration. Log levels qualify however few rows the file
 * has. */
bool ValuesRepeatOrAreLevels(const EnumCandidateTracker &tracker, const Column &column)
{
    return tracker.size * 2U <= tracker.presenceCount || std::ranges::any_of(column.keys, IsLogLevelKey);
}

} // namespace

KeyId CanonicalKeyOf(const KeyIndex &keys, const Column &column)
{
    for (const std::string &key : column.keys)
    {
        const KeyId id = keys.Find(key);
        if (id != INVALID_KEY_ID)
        {
            return id;
        }
    }
    return INVALID_KEY_ID;
}

bool EnumColumnHealth::ShouldDemote(double tolerance, size_t minSamples) const noexcept
{
    if (totalSlots < minSamples)
    {
        return false;
    }
    const double bad = static_cast<double>(longValueSlots) + static_cast<double>(wrongTypeSlots);
    return bad > tolerance * static_cast<double>(totalSlots);
}

void EnumCandidateTracker::Observe(std::string_view bytes)
{
    if (killed)
    {
        return;
    }
    if (valueMaxLen != 0 && bytes.size() > valueMaxLen)
    {
        ++longValueCount;
        if (presenceCount >= ENUM_HEALTH_MIN_SAMPLES &&
            static_cast<double>(longValueCount) > ENUM_HEALTH_TOLERANCE_RATIO * static_cast<double>(presenceCount))
        {
            killed = true;
            values = {};
            seen = {};
            size = 0;
        }
        return;
    }
    if (seen.contains(bytes))
    {
        return;
    }
    if (size >= cap)
    {
        killed = true;
        values = {};
        seen = {};
        size = 0;
        return;
    }
    values.emplace_back(bytes);
    seen.emplace(values.back());
    ++size;
}

ColumnType RouteNoStringBail(
    size_t intObservations, size_t uintObservations, size_t doubleObservations, size_t boolObservations
) noexcept
{
    const bool sawIntegral = intObservations > 0 || uintObservations > 0;
    const bool sawDouble = doubleObservations > 0;
    const bool sawBool = boolObservations > 0;
    const bool sawNumeric = sawIntegral || sawDouble;
    if (sawBool && sawNumeric)
    {
        return ColumnType::Any;
    }
    if (sawBool)
    {
        return ColumnType::Boolean;
    }
    if (sawIntegral && sawDouble)
    {
        return ColumnType::Number;
    }
    if (sawIntegral)
    {
        return ColumnType::Integer;
    }
    if (sawDouble)
    {
        return ColumnType::Floating;
    }
    return ColumnType::Any;
}

bool IsEnumPassEligible(const Column &column) noexcept
{
    if (column.type == ColumnType::Enumeration || column.type == ColumnType::Level)
    {
        return true;
    }
    return column.type == ColumnType::Any && column.autoDetect;
}

void EnumInference::Clear()
{
    mTrackers.clear();
    mDecidedKeys.clear();
    mColumnHealth.clear();
    mLevelRankCache.clear();
    mPendingLevelBubbleKeys.clear();
    mDemotedLevelValues.clear();
    mPendingErrors.clear();
    mLastBatchDemotedKeys.clear();
    mIsStreaming = false;
}

void EnumInference::BeginStreaming()
{
    mTrackers.clear();
    mDecidedKeys.clear();
    mColumnHealth.clear();
    mLevelRankCache.clear();
    mPendingLevelBubbleKeys.clear();
    mDemotedLevelValues.clear();
    mLastBatchDemotedKeys.clear();
    mIsStreaming = true;
}

void EnumInference::SetStreaming(bool streaming) noexcept
{
    mIsStreaming = streaming;
}

bool EnumInference::IsStreaming() const noexcept
{
    return mIsStreaming;
}

void EnumInference::SetValueCap(uint16_t cap) noexcept
{
    mValueCap = std::clamp<uint16_t>(cap, 1, MAX_ENUM_VALUES);
}

uint16_t EnumInference::ValueCap() const noexcept
{
    return mValueCap;
}

void EnumInference::SetValueMaxLen(uint32_t maxLen) noexcept
{
    mValueMaxLen = maxLen;
}

uint32_t EnumInference::ValueMaxLen() const noexcept
{
    return mValueMaxLen;
}

const std::vector<KeyId> &EnumInference::LastBatchDemotedKeys() const noexcept
{
    return mLastBatchDemotedKeys;
}

void EnumInference::ClearLastBatchDemotedKeys() noexcept
{
    mLastBatchDemotedKeys.clear();
}

void EnumInference::ClearDemotedLevelValues() noexcept
{
    mDemotedLevelValues.clear();
}

std::unordered_map<KeyId, LevelValueMap> EnumInference::TakeDemotedLevelValues() noexcept
{
    return std::exchange(mDemotedLevelValues, std::unordered_map<KeyId, LevelValueMap>{});
}

std::vector<ParseError> EnumInference::TakePendingErrors() noexcept
{
    return std::exchange(mPendingErrors, std::vector<ParseError>{});
}

void EnumInference::ReportAliasFailure(
    const KeyIndex &keys, const KeyId canonical, const KeyId alias, const std::string &header
)
{
    assert(false && "an enumeration key could not join the dictionary of its column");
    mPendingErrors.push_back(
        ParseError{
            .message = fmt::format(
                "Column '{}': key '{}' cannot share the values of key '{}'",
                header,
                keys.KeyOf(alias),
                keys.KeyOf(canonical)
            ),
        }
    );
}

std::vector<KeyId> EnumInference::TakePendingLevelBubbleKeys() noexcept
{
    return std::exchange(mPendingLevelBubbleKeys, std::vector<KeyId>{});
}

void EnumInference::EraseTracker(KeyId canonical)
{
    mTrackers.erase(canonical);
}

bool EnumInference::IsDecided(const KeyIndex &keys, const Column &column) const noexcept
{
    // Any of the keys counts, because the canonical key changes when an earlier key of the column first appears.
    return !mDecidedKeys.empty() && std::ranges::any_of(column.keys, [&](const std::string &key) {
        const KeyId id = keys.Find(key);
        return id != INVALID_KEY_ID && mDecidedKeys.contains(id);
    });
}

void EnumInference::ForgetDecision(const KeyIndex &keys, const Column &column)
{
    for (const std::string &key : column.keys)
    {
        mDecidedKeys.erase(keys.Find(key));
    }
}

void EnumInference::ForgetAllDecisions() noexcept
{
    mDecidedKeys.clear();
}

void EnumInference::Decide(ColumnLayout &layout, size_t columnIndex, KeyId canonical, ColumnType type)
{
    layout.SetColumnType(columnIndex, type);
    mDecidedKeys.insert(canonical);
}

EnumColumnHealth &EnumInference::HealthFor(KeyId canonical)
{
    return mColumnHealth[canonical];
}

void EnumInference::EraseHealthAndLevelCache(KeyId canonical)
{
    mColumnHealth.erase(canonical);
    mLevelRankCache.erase(canonical);
}

void EnumInference::RefreshSnapshot(LogData &data, const ColumnLayout &layout)
{
    mLevelRankCache.clear();
    const auto &columns = layout.Columns();
    for (size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex)
    {
        const auto &column = columns[columnIndex];
        if (column.type != ColumnType::Enumeration && column.type != ColumnType::Level)
        {
            continue;
        }
        std::optional<KeyId> canonical;
        for (const std::string &key : column.keys)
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
                    ReportAliasFailure(data.Keys(), *canonical, id, column.header);
                }
            }
        }
        if (column.type == ColumnType::Level)
        {
            RefreshLevelRankCache(data, layout, columnIndex);
        }
    }
}

void EnumInference::RunPassForAppendBatch(
    LogData &data,
    ColumnLayout &layout,
    const std::vector<std::vector<KeyId>> &columnKeyIds,
    size_t oldLineCount,
    std::optional<size_t> &firstBackfilled,
    std::optional<size_t> &lastBackfilled
)
{
    const auto &columns = layout.Columns();
    const size_t totalRows = data.Lines().size();
    if (totalRows == 0 || oldLineCount >= totalRows)
    {
        return;
    }

    auto recordBackfill = [&](size_t columnIndex) {
        if (!firstBackfilled.has_value() || columnIndex < *firstBackfilled)
        {
            firstBackfilled = columnIndex;
        }
        if (!lastBackfilled.has_value() || columnIndex > *lastBackfilled)
        {
            lastBackfilled = columnIndex;
        }
    };

    std::vector<KeyId> resolvedKeys;
    auto resolveKeys = [&](size_t columnIndex) {
        resolvedKeys.clear();
        resolvedKeys.reserve(columnKeyIds[columnIndex].size());
        for (const KeyId id : columnKeyIds[columnIndex])
        {
            if (id != INVALID_KEY_ID)
            {
                resolvedKeys.push_back(id);
            }
        }
    };

    for (size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex)
    {
        const auto &column = columns[columnIndex];
        if (!IsEnumPassEligible(column))
        {
            continue;
        }
        if (columnIndex >= columnKeyIds.size())
        {
            continue;
        }

        if (column.type == ColumnType::Enumeration || column.type == ColumnType::Level)
        {
            resolveKeys(columnIndex);
            if (resolvedKeys.empty())
            {
                continue;
            }
            EnumColumnHealth &health = mColumnHealth[resolvedKeys.front()];

            const EnumDictionary *dictBefore = data.EnumDictionaries().Find(resolvedKeys.front());
            const size_t oldDictSize = (dictBefore != nullptr) ? dictBefore->Size() : 0;

            const bool encodeOk = EncodeColumnRange(data, resolvedKeys, oldLineCount, totalRows, health);
            if (!encodeOk)
            {
                if (column.autoDetect)
                {
                    DemoteColumnFromEnum(data, layout, columnIndex);
                    recordBackfill(columnIndex);
                }
                continue;
            }
            if (column.autoDetect && health.ShouldDemote(ENUM_HEALTH_TOLERANCE_RATIO, ENUM_HEALTH_MIN_SAMPLES))
            {
                DemoteColumnFromEnum(data, layout, columnIndex);
                recordBackfill(columnIndex);
                continue;
            }
            if (column.type == ColumnType::Enumeration && column.autoDetect)
            {
                const EnumDictionary *dictAfter = data.EnumDictionaries().Find(resolvedKeys.front());
                const size_t newDictSize = (dictAfter != nullptr) ? dictAfter->Size() : 0;
                if (newDictSize > oldDictSize && std::ranges::any_of(column.keys, IsLogLevelKey))
                {
                    MaybePromoteToLevel(data, layout, columnIndex);
                }
            }
            const auto &columnAfterMaybe = columns[columnIndex];
            if (columnAfterMaybe.type == ColumnType::Level)
            {
                RefreshLevelRankCache(data, layout, columnIndex);
            }
            continue;
        }

        if (column.keys.empty())
        {
            continue;
        }

        const size_t promotionMinRows = mIsStreaming ? STREAM_PROMOTION_MIN_ROWS : ENUM_PROMOTION_MIN_ROWS;

        resolveKeys(columnIndex);
        if (resolvedKeys.empty() ||
            std::ranges::any_of(resolvedKeys, [this](KeyId id) { return mDecidedKeys.contains(id); }))
        {
            continue;
        }
        const KeyId trackerKey = resolvedKeys.front();

        auto trackerIt = mTrackers.find(trackerKey);
        if (trackerIt == mTrackers.end())
        {
            trackerIt = mTrackers.emplace(trackerKey, EnumCandidateTracker{mValueCap, mValueMaxLen}).first;
        }
        EnumCandidateTracker &tracker = trackerIt->second;

        // Every decision is made row by row against the tracker's running counts, so the outcome does not depend on
        // how the rows are split across calls.
        const size_t scanCap = 2 * promotionMinRows;
        for (size_t row = oldLineCount; row < totalRows; ++row)
        {
            ObserveRow(tracker, data.Lines()[row], resolvedKeys);
            if (tracker.killed)
            {
                Decide(layout, columnIndex, trackerKey, ColumnType::String);
                mTrackers.erase(trackerIt);
                break;
            }
            if (tracker.size > 0 && tracker.size <= mValueCap && tracker.presenceCount >= promotionMinRows)
            {
                PromoteColumnToEnum(data, layout, columnIndex);
                mTrackers.erase(trackerIt);
                recordBackfill(columnIndex);
                break;
            }
            if (tracker.rowsObserved < scanCap)
            {
                continue;
            }
            if (tracker.presenceCount == 0)
            {
                tracker.rowsObserved = 0;
                continue;
            }
            if (tracker.size == 0)
            {
                Decide(
                    layout,
                    columnIndex,
                    trackerKey,
                    RouteNoStringBail(
                        tracker.intObservations,
                        tracker.uintObservations,
                        tracker.doubleObservations,
                        tracker.boolObservations
                    )
                );
                mTrackers.erase(trackerIt);
                break;
            }
            const bool highCardinality =
                !mIsStreaming && static_cast<double>(tracker.size) >
                                     ENUM_CARDINALITY_BAIL_RATIO * static_cast<double>(tracker.presenceCount);
            if (highCardinality)
            {
                Decide(layout, columnIndex, trackerKey, ColumnType::String);
                mTrackers.erase(trackerIt);
                break;
            }
        }
    }
}

ColumnType EnumInference::RescanColumn(
    LogData &data, ColumnLayout &layout, const std::vector<std::vector<KeyId>> &columnKeyIds, size_t columnIndex
)
{
    const auto &columns = layout.Columns();
    if (columnIndex >= columns.size())
    {
        return ColumnType::Any;
    }
    {
        const auto &column = columns[columnIndex];
        if (column.type != ColumnType::Any || !column.autoDetect || column.keys.empty())
        {
            return column.type;
        }
    }
    const size_t totalRows = data.Lines().size();
    if (totalRows == 0 || columnIndex >= columnKeyIds.size())
    {
        return ColumnType::Any;
    }

    std::vector<KeyId> resolvedKeys;
    resolvedKeys.reserve(columnKeyIds[columnIndex].size());
    for (const KeyId id : columnKeyIds[columnIndex])
    {
        if (id != INVALID_KEY_ID)
        {
            resolvedKeys.push_back(id);
        }
    }
    if (resolvedKeys.empty())
    {
        return ColumnType::Any;
    }

    const KeyId trackerKey = resolvedKeys.front();
    mTrackers.erase(trackerKey);
    ForgetDecision(data.Keys(), columns[columnIndex]);

    EnumCandidateTracker tracker{mValueCap, mValueMaxLen};
    for (size_t row = 0; row < totalRows; ++row)
    {
        ObserveRow(tracker, data.Lines()[row], resolvedKeys);
        if (tracker.killed)
        {
            break;
        }
    }

    if (tracker.killed)
    {
        Decide(layout, columnIndex, trackerKey, ColumnType::String);
    }
    else if (
        tracker.size > 0 && tracker.size <= mValueCap && tracker.presenceCount >= 2 &&
        ValuesRepeatOrAreLevels(tracker, columns[columnIndex])
    )
    {
        PromoteColumnToEnum(data, layout, columnIndex);
    }
    else if (tracker.size == 0 && tracker.presenceCount > 0)
    {
        Decide(
            layout,
            columnIndex,
            trackerKey,
            RouteNoStringBail(
                tracker.intObservations, tracker.uintObservations, tracker.doubleObservations, tracker.boolObservations
            )
        );
    }
    return layout.Columns()[columnIndex].type;
}

bool EnumInference::Finalize(LogData &data, ColumnLayout &layout)
{
    bool promoted = false;
    const auto &columns = layout.Columns();
    if (!mTrackers.empty())
    {
        for (size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex)
        {
            const auto &column = columns[columnIndex];
            if (column.type != ColumnType::Any || !column.autoDetect || column.keys.empty())
            {
                continue;
            }
            const KeyId trackerKey = data.Keys().Find(column.keys.front());
            if (trackerKey == INVALID_KEY_ID)
            {
                continue;
            }
            auto trackerIt = mTrackers.find(trackerKey);
            if (trackerIt == mTrackers.end())
            {
                continue;
            }
            const EnumCandidateTracker &tracker = trackerIt->second;
            if (tracker.killed)
            {
                Decide(layout, columnIndex, trackerKey, ColumnType::String);
                continue;
            }
            if (tracker.size > 0 && tracker.size <= mValueCap && tracker.presenceCount >= 2 &&
                ValuesRepeatOrAreLevels(tracker, column))
            {
                PromoteColumnToEnum(data, layout, columnIndex);
                promoted = true;
                continue;
            }
            if (tracker.size == 0 && tracker.presenceCount > 0)
            {
                Decide(
                    layout,
                    columnIndex,
                    trackerKey,
                    RouteNoStringBail(
                        tracker.intObservations,
                        tracker.uintObservations,
                        tracker.doubleObservations,
                        tracker.boolObservations
                    )
                );
                continue;
            }
        }
    }

    {
        const auto &columnsForDemote = layout.Columns();
        for (size_t columnIndex = 0; columnIndex < columnsForDemote.size(); ++columnIndex)
        {
            const auto &column = columnsForDemote[columnIndex];
            if ((column.type != ColumnType::Enumeration && column.type != ColumnType::Level) || !column.autoDetect ||
                column.keys.empty())
            {
                continue;
            }
            const KeyId canonical = data.Keys().Find(column.keys.front());
            if (canonical == INVALID_KEY_ID)
            {
                continue;
            }
            const auto healthIt = mColumnHealth.find(canonical);
            if (healthIt == mColumnHealth.end())
            {
                continue;
            }
            const EnumColumnHealth &health = healthIt->second;
            if (health.totalSlots == 0)
            {
                continue;
            }
            if (health.ShouldDemote(ENUM_HEALTH_TOLERANCE_RATIO, /*minSamples=*/1U))
            {
                DemoteColumnFromEnum(data, layout, columnIndex, /*recordForBatch=*/false);
                continue;
            }
            // A streamed load promotes after a few rows, so a column of all-distinct values reaches here as an
            // enumeration. Its dictionary then holds one value per present cell, which an enumeration should not.
            if (column.type == ColumnType::Enumeration)
            {
                const EnumDictionary *dictionary = data.EnumDictionaries().Find(canonical);
                const size_t presentCells = health.totalSlots - health.longValueSlots - health.wrongTypeSlots;
                if (dictionary != nullptr && presentCells >= 2 && dictionary->Size() == presentCells)
                {
                    DemoteColumnFromEnum(data, layout, columnIndex, /*recordForBatch=*/false);
                }
            }
        }
    }

    mTrackers.clear();
    mIsStreaming = false;
    return promoted;
}

} // namespace loglib::internal
