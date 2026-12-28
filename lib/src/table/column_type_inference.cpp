#include "loglib/table/internal/column_type_inference.hpp"

#include "loglib/config/column.hpp"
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
#include <unordered_set>
#include <utility>
#include <vector>

namespace loglib::internal
{

namespace
{

/** Feeds the value a row holds under the first key in keys that has one into evidence. A null is no value. */
void ObserveRow(ColumnEvidence &evidence, const LogLine &line, const std::vector<KeyId> &keys)
{
    const CompactLogValue *slot = nullptr;
    for (const KeyId id : keys)
    {
        const CompactLogValue *cell = line.FindCompact(id);
        if (cell != nullptr && cell->tag != CompactTag::Monostate)
        {
            slot = cell;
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

/**
 * Whether a finished column's values repeat enough to be an enumeration. Log levels qualify however few rows the file
 * has.
 */
bool ValuesRepeatOrAreLevels(const ColumnEvidence &evidence, const Column &column)
{
    return evidence.seen.size() * 2U <= evidence.presenceCount || HasLevelKey(column);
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

bool HasLevelKey(const Column &column) noexcept
{
    return std::ranges::any_of(column.keys, IsLevelKeyName);
}

void EnumColumnHealth::Add(const EnumColumnHealth &rows)
{
    totalSlots += rows.totalSlots;
    longValueSlots += rows.longValueSlots;
    wrongTypeSlots += rows.wrongTypeSlots;
    valueRows.resize(std::max(valueRows.size(), rows.valueRows.size()));
    for (size_t valueId = 0; valueId < rows.valueRows.size(); ++valueId)
    {
        valueRows[valueId] += rows.valueRows[valueId];
    }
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
            seen = {};
        }
        return;
    }
    if (seen.contains(bytes))
    {
        return;
    }
    if (seen.size() >= cap)
    {
        killed = true;
        seen = {};
        return;
    }
    seen.emplace(bytes);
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
    mReportedLevelColumns.clear();
    mChanges = {};
    mPendingErrors.clear();
}

void ColumnTypeInference::SetValueCap(uint16_t valueCap) noexcept
{
    mValueCap = std::clamp<uint16_t>(valueCap, 1, MAX_ENUM_VALUES);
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
    assert(columnIndex < layout.Columns().size());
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
    // RefreshDictionaries has interned every key of the column.
    const KeyId canonical = data.Keys().Find(column.keys.front());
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
    mReportedLevelColumns.erase(canonical);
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
    assert(columnKeyIds.size() == columns.size());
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

    const auto passOf = [&](size_t columnIndex) {
        ColumnPass pass;
        pass.keys = resolvedKeys;
        pass.countValueRows = HasLevelKey(columns[columnIndex]);
        return pass;
    };

    // The columns that are enumerations already are encoded together. What is left for the loop below is to add their
    // new values and to look at the result, column by column. A column that shares a key with an earlier one is encoded
    // in the loop, because a shared cell belongs to the column that comes first.
    std::vector<ColumnPass> passes;
    std::unordered_set<KeyId> earlierKeys;
    for (size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex)
    {
        resolveKeys(columnIndex);
        const ColumnType type = columns[columnIndex].type;
        const bool isEncoded = type == ColumnType::Enumeration || type == ColumnType::Level;
        const auto isShared = [&earlierKeys](KeyId id) { return earlierKeys.contains(id); };
        if (isEncoded && !resolvedKeys.empty() && std::ranges::none_of(resolvedKeys, isShared))
        {
            passes.push_back(passOf(columnIndex));
        }
        earlierKeys.insert(resolvedKeys.begin(), resolvedKeys.end());
    }
    EncodeKnownValues(data, passes, firstNewRow, totalRows);
    auto nextPass = passes.begin();

    for (size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex)
    {
        const auto &column = columns[columnIndex];
        if (!TakesPartInDetection(column))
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
            ColumnPass ownPass;
            const bool wasEncodedTogether = nextPass != passes.end() && nextPass->keys == resolvedKeys;
            if (!wasEncodedTogether)
            {
                ownPass = passOf(columnIndex);
                EncodeKnownValues(data, std::span(&ownPass, 1), firstNewRow, totalRows);
            }
            ColumnPass &pass = wasEncodedTogether ? *nextPass++ : ownPass;
            EnumColumnHealth &health = mColumnHealth[resolvedKeys.front()];

            const bool encodeOk = EncodeNewValues(data, pass);
            health.Add(pass.counts);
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
            if (column.autoDetect && pass.countValueRows)
            {
                SettleLevelType(data, layout, columnIndex);
            }
            else if (column.type == ColumnType::Level)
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
            evidenceIt = mEvidence.emplace(canonicalKey, ColumnEvidence{mValueCap, MAX_ENUM_CANDIDATE_LEN}).first;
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
            if (!evidence.seen.empty() && evidence.seen.size() <= mValueCap &&
                evidence.presenceCount >= ENUM_PROMOTION_MIN_ROWS)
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
            if (evidence.seen.empty())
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

bool ColumnTypeInference::HasLongEnumerationValues(
    const LogData &data, const ColumnLayout &layout, size_t columnIndex
) const
{
    const Column &column = layout.Columns()[columnIndex];
    if (column.type != ColumnType::Enumeration)
    {
        return false;
    }
    const auto health = mColumnHealth.find(CanonicalKeyOf(data.Keys(), column));
    return health != mColumnHealth.end() && health->second.longValueSlots > 0;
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
    assert(columnKeyIds.size() == columns.size());
    if (totalRows == 0)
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

    ColumnEvidence evidence{mValueCap, MAX_ENUM_CANDIDATE_LEN};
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
        !evidence.seen.empty() && evidence.seen.size() <= mValueCap && evidence.presenceCount >= 2 &&
        ValuesRepeatOrAreLevels(evidence, columns[columnIndex])
    )
    {
        PromoteColumnToEnum(data, layout, columnIndex);
        if (HasLongEnumerationValues(data, layout, columnIndex))
        {
            DemoteColumnFromEnum(data, layout, columnIndex);
        }
    }
    else if (evidence.seen.empty() && evidence.presenceCount > 0)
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
            // ObserveNewRows drops the evidence of a column it can decide from any value, and promotes one as soon
            // as it has enough strings. What is left to decide here are columns without a string.
            const ColumnEvidence &evidence = evidenceIt->second;
            if (evidence.seen.empty() && evidence.presenceCount > 0)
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
            if (health.ShouldDemote(ENUM_HEALTH_TOLERANCE_RATIO, /*minSamples=*/1U) ||
                HasLongEnumerationValues(data, layout, columnIndex))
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
