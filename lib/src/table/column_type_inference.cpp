#include "loglib/table/internal/column_type_inference.hpp"

#include "loglib/config/column_layout.hpp"
#include "loglib/config/log_configuration.hpp"
#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/line_source.hpp"
#include "loglib/core/log_data.hpp"
#include "loglib/core/log_level.hpp"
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

/** Feeds the value a row holds under the first present key in keys into evidence. */
void ObserveRow(ColumnEvidence &evidence, const LogLine &line, const std::vector<KeyId> &keys)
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
    ++evidence.rowsObserved;
    if (slot == nullptr)
    {
        return;
    }
    ++evidence.presenceCount;
    if (const std::optional<std::string_view> bytes = line.PeekStringView(*slot); bytes.has_value())
    {
        evidence.Observe(*bytes);
    }
    else if (slot->tag == CompactTag::Int64)
    {
        ++evidence.intObservations;
    }
    else if (slot->tag == CompactTag::Uint64)
    {
        ++evidence.uintObservations;
    }
    else if (slot->tag == CompactTag::Double)
    {
        ++evidence.doubleObservations;
    }
    else if (slot->tag == CompactTag::Bool)
    {
        ++evidence.boolObservations;
    }
}

/** Whether a finished column's values repeat enough to be an enumeration. Log levels qualify however few rows the file
 * has. */
bool ValuesRepeatOrAreLevels(const ColumnEvidence &evidence, const Column &column)
{
    return evidence.size * 2U <= evidence.presenceCount || std::ranges::any_of(column.keys, IsLevelKeyName);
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

void ColumnEvidence::Observe(std::string_view bytes)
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

ColumnType TypeFromNonStringCounts(
    size_t intObservations,
    size_t uintObservations,
    size_t doubleObservations,
    size_t boolObservations,
    size_t longStringObservations
) noexcept
{
    const bool sawIntegral = intObservations > 0 || uintObservations > 0;
    const bool sawDouble = doubleObservations > 0;
    const bool sawBool = boolObservations > 0;
    const bool sawNumeric = sawIntegral || sawDouble;
    if (longStringObservations > 0)
    {
        return sawBool || sawNumeric ? ColumnType::Any : ColumnType::String;
    }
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

bool TakesPartInDetection(const Column &column) noexcept
{
    if (column.type == ColumnType::Enumeration || column.type == ColumnType::Level)
    {
        return true;
    }
    return column.type == ColumnType::Any && column.autoDetect;
}

void ColumnTypeInference::Reset()
{
    mEvidence.clear();
    mDecidedKeys.clear();
    mColumnHealth.clear();
    mLevelRankCache.clear();
    mChanges = {};
    mPendingErrors.clear();
}

void ColumnTypeInference::SetLimits(uint16_t valueCap, uint32_t valueMaxLen) noexcept
{
    mValueCap = std::clamp<uint16_t>(valueCap, 1, MAX_ENUM_VALUES);
    mValueMaxLen = valueMaxLen;
}

uint16_t ColumnTypeInference::ValueCap() const noexcept
{
    return mValueCap;
}

uint32_t ColumnTypeInference::ValueMaxLen() const noexcept
{
    return mValueMaxLen;
}

ColumnTypeInference::Changes ColumnTypeInference::TakeChanges() noexcept
{
    Changes changes = std::exchange(mChanges, Changes{});
    changes.errors = std::exchange(mPendingErrors, std::vector<ParseError>{});
    return changes;
}

void ColumnTypeInference::RecordRewrite(size_t columnIndex) noexcept
{
    auto &range = mChanges.rewrittenColumns;
    if (!range.has_value())
    {
        range.emplace(columnIndex, columnIndex);
        return;
    }
    range->first = std::min(range->first, columnIndex);
    range->second = std::max(range->second, columnIndex);
}

void ColumnTypeInference::ReportAliasFailure(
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

bool ColumnTypeInference::IsAwaitingDetection(const KeyIndex &keys, const Column &column) const noexcept
{
    if (column.type != ColumnType::Any || !column.autoDetect)
    {
        return false;
    }
    // A decision under any of the keys counts, because the canonical key changes when an earlier key of the column
    // first appears.
    return mDecidedKeys.empty() || std::ranges::none_of(column.keys, [&](const std::string &key) {
               const KeyId id = keys.Find(key);
               return id != INVALID_KEY_ID && mDecidedKeys.contains(id);
           });
}

void ColumnTypeInference::ForgetDecision(const KeyIndex &keys, const Column &column)
{
    for (const std::string &key : column.keys)
    {
        mDecidedKeys.erase(keys.Find(key));
    }
}

void ColumnTypeInference::Decide(ColumnLayout &layout, size_t columnIndex, KeyId canonical, ColumnType type)
{
    layout.SetColumnType(columnIndex, type);
    mDecidedKeys.insert(canonical);
}

void ColumnTypeInference::Refresh(LogData &data, const ColumnLayout &layout)
{
    mDecidedKeys.clear();
    RefreshDictionaries(data, layout);
}

void ColumnTypeInference::ApplyUserType(
    LogData &data, ColumnLayout &layout, size_t columnIndex, ColumnType previousType
)
{
    mChanges = {};
    if (columnIndex >= layout.Columns().size())
    {
        return;
    }
    const Column column = layout.Columns()[columnIndex];
    ForgetDecision(data.Keys(), column);
    if (!column.keys.empty())
    {
        if (const KeyId canonical = data.Keys().Find(column.keys.front()); canonical != INVALID_KEY_ID)
        {
            mEvidence.erase(canonical);
        }
    }

    if (column.type != ColumnType::Enumeration && column.type != ColumnType::Level)
    {
        DropDictionary(data, layout, columnIndex);
        return;
    }

    RefreshDictionaries(data, layout);
    if (column.keys.empty())
    {
        return;
    }
    const KeyId canonical = data.Keys().Find(column.keys.front());
    if (canonical == INVALID_KEY_ID)
    {
        return;
    }
    EnumColumnHealth &health = mColumnHealth[canonical];
    if (previousType != ColumnType::Enumeration && previousType != ColumnType::Level)
    {
        health = EnumColumnHealth{};
    }
    if (!EncodeColumnRangeAsEnum(data, layout.Columns()[columnIndex], 0U, data.Lines().size(), health))
    {
        DemoteColumnFromEnum(data, layout, columnIndex);
        return;
    }
    if (column.type == ColumnType::Level)
    {
        RefreshLevelRankCache(data, layout, columnIndex);
    }
}

void ColumnTypeInference::DropDictionary(LogData &data, ColumnLayout &layout, size_t columnIndex)
{
    const Column &column = layout.Columns()[columnIndex];
    if (column.keys.empty())
    {
        return;
    }
    const KeyId canonical = data.Keys().Find(column.keys.front());
    if (canonical == INVALID_KEY_ID)
    {
        return;
    }
    if (data.EnumDictionaries().Find(canonical) != nullptr)
    {
        // Demotion works on an enumeration column, so the column is one for the length of the call.
        const ColumnType targetType = column.type;
        layout.SetColumnType(columnIndex, ColumnType::Enumeration);
        DemoteColumnFromEnum(data, layout, columnIndex);
        layout.SetColumnType(columnIndex, targetType);
    }
    mColumnHealth.erase(canonical);
    mLevelRankCache.erase(canonical);
}

void ColumnTypeInference::RefreshDictionaries(LogData &data, const ColumnLayout &layout)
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

ColumnTypeInference::Changes ColumnTypeInference::ObserveNewRows(
    LogData &data, ColumnLayout &layout, const ColumnKeyIds &columnKeyIds, size_t firstNewRow
)
{
    mChanges = {};
    const auto &columns = layout.Columns();
    const size_t totalRows = data.Lines().size();
    if (totalRows == 0 || firstNewRow >= totalRows)
    {
        return TakeChanges();
    }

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
        if (!TakesPartInDetection(column))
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

            const bool encodeOk = EncodeColumnRange(data, resolvedKeys, firstNewRow, totalRows, health);
            if (!encodeOk)
            {
                if (column.autoDetect)
                {
                    DemoteColumnFromEnum(data, layout, columnIndex);
                    RecordRewrite(columnIndex);
                }
                continue;
            }
            if (column.autoDetect && health.ShouldDemote(ENUM_HEALTH_TOLERANCE_RATIO, ENUM_HEALTH_MIN_SAMPLES))
            {
                DemoteColumnFromEnum(data, layout, columnIndex);
                RecordRewrite(columnIndex);
                continue;
            }
            if (column.type == ColumnType::Enumeration && column.autoDetect)
            {
                const EnumDictionary *dictAfter = data.EnumDictionaries().Find(resolvedKeys.front());
                const size_t newDictSize = (dictAfter != nullptr) ? dictAfter->Size() : 0;
                if (newDictSize > oldDictSize && std::ranges::any_of(column.keys, IsLevelKeyName))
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

        resolveKeys(columnIndex);
        if (resolvedKeys.empty() ||
            std::ranges::any_of(resolvedKeys, [this](KeyId id) { return mDecidedKeys.contains(id); }))
        {
            continue;
        }
        const KeyId canonicalKey = resolvedKeys.front();

        auto evidenceIt = mEvidence.find(canonicalKey);
        if (evidenceIt == mEvidence.end())
        {
            evidenceIt = mEvidence.emplace(canonicalKey, ColumnEvidence{mValueCap, mValueMaxLen}).first;
        }
        ColumnEvidence &evidence = evidenceIt->second;

        // Every decision is made row by row against the evidence's running counts, so the outcome does not depend on
        // how the rows are split across calls.
        const size_t scanCap = 2 * ENUM_PROMOTION_MIN_ROWS;
        for (size_t row = firstNewRow; row < totalRows; ++row)
        {
            ObserveRow(evidence, data.Lines()[row], resolvedKeys);
            if (evidence.killed)
            {
                Decide(layout, columnIndex, canonicalKey, ColumnType::String);
                mEvidence.erase(evidenceIt);
                break;
            }
            if (evidence.size > 0 && evidence.size <= mValueCap && evidence.presenceCount >= ENUM_PROMOTION_MIN_ROWS)
            {
                PromoteColumnToEnum(data, layout, columnIndex);
                mEvidence.erase(evidenceIt);
                RecordRewrite(columnIndex);
                break;
            }
            if (evidence.rowsObserved < scanCap)
            {
                continue;
            }
            if (evidence.presenceCount == 0)
            {
                evidence.rowsObserved = 0;
                continue;
            }
            if (evidence.size == 0)
            {
                Decide(
                    layout,
                    columnIndex,
                    canonicalKey,
                    TypeFromNonStringCounts(
                        evidence.intObservations,
                        evidence.uintObservations,
                        evidence.doubleObservations,
                        evidence.boolObservations,
                        evidence.longValueCount
                    )
                );
                mEvidence.erase(evidenceIt);
                break;
            }
        }
    }
    return TakeChanges();
}

void ColumnTypeInference::Redetect(
    LogData &data, ColumnLayout &layout, const ColumnKeyIds &columnKeyIds, size_t columnIndex
)
{
    mChanges = {};
    const auto &columns = layout.Columns();
    if (columnIndex >= columns.size())
    {
        return;
    }
    {
        const auto &column = columns[columnIndex];
        if (column.type != ColumnType::Any || !column.autoDetect || column.keys.empty())
        {
            return;
        }
    }
    const size_t totalRows = data.Lines().size();
    if (totalRows == 0 || columnIndex >= columnKeyIds.size())
    {
        return;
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
        return;
    }

    const KeyId canonicalKey = resolvedKeys.front();
    mEvidence.erase(canonicalKey);
    ForgetDecision(data.Keys(), columns[columnIndex]);

    ColumnEvidence evidence{mValueCap, mValueMaxLen};
    for (size_t row = 0; row < totalRows; ++row)
    {
        ObserveRow(evidence, data.Lines()[row], resolvedKeys);
        if (evidence.killed)
        {
            break;
        }
    }

    if (evidence.killed)
    {
        Decide(layout, columnIndex, canonicalKey, ColumnType::String);
    }
    else if (
        evidence.size > 0 && evidence.size <= mValueCap && evidence.presenceCount >= 2 &&
        ValuesRepeatOrAreLevels(evidence, columns[columnIndex])
    )
    {
        PromoteColumnToEnum(data, layout, columnIndex);
    }
    else if (evidence.size == 0 && evidence.presenceCount > 0)
    {
        Decide(
            layout,
            columnIndex,
            canonicalKey,
            TypeFromNonStringCounts(
                evidence.intObservations,
                evidence.uintObservations,
                evidence.doubleObservations,
                evidence.boolObservations,
                evidence.longValueCount
            )
        );
    }
}

ColumnTypeInference::Changes ColumnTypeInference::Finish(LogData &data, ColumnLayout &layout)
{
    mChanges = {};
    const auto &columns = layout.Columns();
    if (!mEvidence.empty())
    {
        for (size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex)
        {
            const auto &column = columns[columnIndex];
            if (column.type != ColumnType::Any || !column.autoDetect || column.keys.empty())
            {
                continue;
            }
            const KeyId canonicalKey = data.Keys().Find(column.keys.front());
            if (canonicalKey == INVALID_KEY_ID)
            {
                continue;
            }
            const auto evidenceIt = mEvidence.find(canonicalKey);
            if (evidenceIt == mEvidence.end())
            {
                continue;
            }
            const ColumnEvidence &evidence = evidenceIt->second;
            if (evidence.killed)
            {
                Decide(layout, columnIndex, canonicalKey, ColumnType::String);
                continue;
            }
            if (evidence.size > 0 && evidence.size <= mValueCap && evidence.presenceCount >= 2 &&
                ValuesRepeatOrAreLevels(evidence, column))
            {
                PromoteColumnToEnum(data, layout, columnIndex);
                continue;
            }
            if (evidence.size == 0 && evidence.presenceCount > 0)
            {
                Decide(
                    layout,
                    columnIndex,
                    canonicalKey,
                    TypeFromNonStringCounts(
                        evidence.intObservations,
                        evidence.uintObservations,
                        evidence.doubleObservations,
                        evidence.boolObservations,
                        evidence.longValueCount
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
                DemoteColumnFromEnum(data, layout, columnIndex);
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
                    DemoteColumnFromEnum(data, layout, columnIndex);
                }
            }
        }
    }

    mEvidence.clear();
    return TakeChanges();
}

} // namespace loglib::internal
