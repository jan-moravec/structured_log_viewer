#include "loglib/table/column_type_health.hpp"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/enumerable_thread_specific.h>
#include <oneapi/tbb/parallel_for.h>

#include <cstddef>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace loglib
{

bool TagMatchesType(CompactTag tag, ColumnType declaredType) noexcept
{
    using Type = ColumnType;
    using Tag = CompactTag;
    if (tag == Tag::Monostate)
    {
        return false;
    }
    switch (declaredType)
    {
    case Type::Any:
        return true;
    case Type::String:
        return tag == Tag::Slice || tag == Tag::OwnedString || tag == Tag::DictRef;
    case Type::Boolean:
        return tag == Tag::Bool;
    case Type::Integer:
        return tag == Tag::Int64 || tag == Tag::Uint64;
    case Type::Floating:
        return tag == Tag::Double;
    case Type::Number:
        return tag == Tag::Int64 || tag == Tag::Uint64 || tag == Tag::Double;
    case Type::Time:
        // Timestamp is the natural tag. Epoch integers use the same comparator, so they count as matching too.
        return tag == Tag::Timestamp || tag == Tag::Int64 || tag == Tag::Uint64;
    case Type::Enumeration:
    case Type::Level:
        // Only DictRef matches. Unencoded OwnedString slots are the over-cap values that the diagnostic reports.
        return tag == Tag::DictRef;
    }
    return false;
}

namespace
{

/** Rows below this count are not worth handing to another thread. */
constexpr size_t MIN_ROWS_PER_TASK = 4096;

/** What counting one column needs: the ids of its keys and its type, and the place of its result. */
struct ColumnToCount
{
    std::vector<KeyId> keys;
    ColumnType type = ColumnType::Any;
    size_t resultIndex = 0;
};

/** The counts of one column over the rows that one worker thread has seen. */
struct ColumnCounts
{
    size_t present = 0;
    size_t matching = 0;
};

} // namespace

std::vector<ColumnTypeHealth> ComputeColumnTypeHealth(
    std::span<const LogLine> lines, const KeyIndex &keys, std::span<const Column> columns
)
{
    std::vector<ColumnTypeHealth> health(columns.size());
    std::vector<ColumnToCount> toCount;
    toCount.reserve(columns.size());
    for (size_t index = 0; index < columns.size(); ++index)
    {
        health[index].totalSlots = lines.size();
        ColumnToCount column{.keys = {}, .type = columns[index].type, .resultIndex = index};
        for (const std::string &key : columns[index].keys)
        {
            const KeyId id = keys.Find(key);
            if (id != INVALID_KEY_ID)
            {
                column.keys.push_back(id);
            }
        }
        if (!column.keys.empty())
        {
            toCount.push_back(std::move(column));
        }
    }
    if (toCount.empty())
    {
        return health;
    }

    tbb::enumerable_thread_specific<std::vector<ColumnCounts>> workerCounts{[&] {
        return std::vector<ColumnCounts>(toCount.size());
    }};
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, lines.size(), MIN_ROWS_PER_TASK), [&](const tbb::blocked_range<size_t> &range) {
            std::vector<ColumnCounts> &counts = workerCounts.local();
            for (const LogLine &line : lines.subspan(range.begin(), range.size()))
            {
                for (size_t index = 0; index < toCount.size(); ++index)
                {
                    const CompactLogValue *slot = nullptr;
                    for (const KeyId id : toCount[index].keys)
                    {
                        const CompactLogValue *cell = line.FindCompact(id);
                        if (cell != nullptr && cell->tag != CompactTag::Monostate)
                        {
                            slot = cell;
                            break;
                        }
                    }
                    if (slot == nullptr)
                    {
                        continue;
                    }
                    ++counts[index].present;
                    if (TagMatchesType(slot->tag, toCount[index].type))
                    {
                        ++counts[index].matching;
                    }
                }
            }
        }
    );

    for (const std::vector<ColumnCounts> &counts : workerCounts)
    {
        for (size_t index = 0; index < toCount.size(); ++index)
        {
            health[toCount[index].resultIndex].presentSlots += counts[index].present;
            health[toCount[index].resultIndex].matchingSlots += counts[index].matching;
        }
    }
    return health;
}

ColumnTypeHealth ComputeColumnTypeHealth(std::span<const LogLine> lines, const KeyIndex &keys, const Column &column)
{
    return ComputeColumnTypeHealth(lines, keys, std::span<const Column>(&column, 1)).front();
}

} // namespace loglib
