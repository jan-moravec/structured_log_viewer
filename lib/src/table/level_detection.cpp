#include "loglib/table/internal/column_type_inference.hpp"

#include "loglib/config/column.hpp"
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
#include <chrono>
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

bool HoldsLevels(const EnumColumnHealth &health, std::span<const LogLevel> ranks) noexcept
{
    size_t levelValues = 0;
    size_t levelRows = 0;
    for (size_t valueId = 0; valueId < ranks.size(); ++valueId)
    {
        if (ranks[valueId] == LogLevel::Unknown)
        {
            continue;
        }
        ++levelValues;
        levelRows += valueId < health.valueRows.size() ? health.valueRows[valueId] : 0;
    }
    if (levelValues == 0)
    {
        return false;
    }
    // Rows whose value is too long or of the wrong type have no level either.
    const size_t otherRows = health.totalSlots - levelRows;
    if (otherRows <= 1 ||
        static_cast<double>(otherRows) <= ENUM_HEALTH_TOLERANCE_RATIO * static_cast<double>(health.totalSlots))
    {
        return true;
    }
    return (ranks.size() - levelValues) * LEVEL_DICT_TOLERANCE_RATIO <= levelValues;
}

void ColumnTypeInference::SettleLevelType(const LogData &data, ColumnLayout &layout, size_t columnIndex)
{
    const Column &column = layout.Columns()[columnIndex];
    assert(column.autoDetect && HasLevelKey(column));
    RefreshLevelRankCache(data, layout, columnIndex);
    const KeyId canonical = CanonicalKeyOf(data.Keys(), column);
    const EnumColumnHealth &health = mColumnHealth[canonical];
    // A column that starts out as a Level column gets here with fewer rows than detection needs.
    if (health.totalSlots < ENUM_PROMOTION_MIN_ROWS)
    {
        return;
    }
    const bool wasLevel = column.type == ColumnType::Level;
    const bool isLevel = HoldsLevels(health, mLevelRankCache[canonical]);
    if (isLevel == wasLevel)
    {
        return;
    }
    if (isLevel)
    {
        layout.SetColumnType(columnIndex, ColumnType::Level);
        if (mReportedLevelColumns.insert(canonical).second)
        {
            mChanges.newLevelColumns.push_back(canonical);
        }
        return;
    }
    const EnumDictionary *dictionary = data.EnumDictionaries().Find(canonical);
    assert(dictionary != nullptr);
    RecordLevelValues(canonical, *dictionary);
    layout.SetColumnType(columnIndex, ColumnType::Enumeration);
}

void ColumnTypeInference::RecordLevelValues(KeyId canonical, const EnumDictionary &dictionary)
{
    const auto ranksIt = mLevelRankCache.find(canonical);
    if (ranksIt == mLevelRankCache.end())
    {
        return;
    }
    LevelValueMap values;
    const std::vector<LogLevel> &ranks = ranksIt->second;
    const size_t known = std::min<size_t>(ranks.size(), dictionary.Size());
    for (size_t valueId = 0; valueId < known; ++valueId)
    {
        if (ranks[valueId] != LogLevel::Unknown)
        {
            values[ranks[valueId]].emplace_back(dictionary.Resolve(static_cast<EnumValueId>(valueId)));
        }
    }
    if (values.empty())
    {
        return;
    }
    auto &recorded = mChanges.levelValuesBeforeDemotion;
    const auto entry = std::ranges::find(recorded, canonical, &std::pair<KeyId, LevelValueMap>::first);
    if (entry == recorded.end())
    {
        recorded.emplace_back(canonical, std::move(values));
    }
    else
    {
        entry->second = std::move(values);
    }
}

void ColumnTypeInference::RefreshLevelRankCache(const LogData &data, const ColumnLayout &layout, size_t columnIndex)
{
    const Column &column = layout.Columns()[columnIndex];
    assert(column.type == ColumnType::Enumeration || column.type == ColumnType::Level);

    const KeyId canonical = CanonicalKeyOf(data.Keys(), column);
    if (canonical == INVALID_KEY_ID)
    {
        return;
    }
    const EnumDictionary *dict = data.EnumDictionaries().Find(canonical);
    assert(dict != nullptr);

    // Dictionaries only grow while the cache holds their ranks, so only the new values need a rank.
    std::vector<LogLevel> &ranks = mLevelRankCache[canonical];
    ranks.reserve(dict->Size());
    for (size_t valueId = ranks.size(); valueId < dict->Size(); ++valueId)
    {
        const std::string_view bytes = dict->Resolve(static_cast<EnumValueId>(valueId));
        const std::optional<LogLevel> level = ResolveLevel(bytes, column.levelMapping);
        ranks.push_back(level.value_or(LogLevel::Unknown));
    }
}

const std::vector<LogLevel> *ColumnTypeInference::LevelRanks(
    const LogData &data, const ColumnLayout &layout, size_t columnIndex
) const noexcept
{
    const auto &columns = layout.Columns();
    if (columnIndex >= columns.size())
    {
        return nullptr;
    }
    const auto &column = columns[columnIndex];
    if (column.type != ColumnType::Level)
    {
        return nullptr;
    }
    const KeyId canonical = CanonicalKeyOf(data.Keys(), column);
    if (canonical == INVALID_KEY_ID)
    {
        return nullptr;
    }
    const auto it = mLevelRankCache.find(canonical);
    if (it == mLevelRankCache.end())
    {
        return nullptr;
    }
    return &it->second;
}

} // namespace loglib::internal
