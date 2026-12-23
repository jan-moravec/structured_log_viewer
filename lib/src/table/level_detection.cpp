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

void ColumnTypeInference::MaybePromoteToLevel(LogData &data, ColumnLayout &layout, size_t columnIndex)
{
    // The callers pass an enumeration column that takes part in detection, has a level key and has its values in
    // a dictionary.
    const Column &column = layout.Columns()[columnIndex];
    assert(column.type == ColumnType::Enumeration && column.autoDetect);
    const KeyId canonical = CanonicalKeyOf(data.Keys(), column);
    const EnumDictionary *dict = data.EnumDictionaries().Find(canonical);
    assert(dict != nullptr);

    size_t canonicalEntries = 0;
    size_t unrecognizedEntries = 0;
    for (size_t valueId = 0; valueId < dict->Size(); ++valueId)
    {
        const std::string_view bytes = dict->Resolve(static_cast<EnumValueId>(valueId));
        if (ResolveLevel(bytes, column.levelMapping).has_value())
        {
            ++canonicalEntries;
        }
        else
        {
            ++unrecognizedEntries;
        }
    }
    if (canonicalEntries == 0 || unrecognizedEntries * LEVEL_DICT_TOLERANCE_RATIO > canonicalEntries)
    {
        return;
    }

    layout.SetColumnType(columnIndex, ColumnType::Level);
    RefreshLevelRankCache(data, layout, columnIndex);
    mChanges.newLevelColumns.push_back(canonical);
}

void ColumnTypeInference::RefreshLevelRankCache(const LogData &data, const ColumnLayout &layout, size_t columnIndex)
{
    const Column &column = layout.Columns()[columnIndex];
    assert(column.type == ColumnType::Level);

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
