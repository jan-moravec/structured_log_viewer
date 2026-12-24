#include "loglib/query/level_counts.hpp"

#include "loglib/core/enum_dictionary.hpp"
#include "loglib/core/log_level.hpp"
#include "loglib/table/log_table.hpp"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace loglib
{

namespace
{

/** Rows below this count are not worth handing to another thread. */
constexpr size_t MIN_ROWS_PER_TASK = 8192;

} // namespace

void CountLevelsByPosition(
    const LogTable &table, size_t levelColumn, std::span<const size_t> rows, std::span<LevelBucket> buckets
)
{
    std::ranges::fill(buckets, LevelBucket{});
    if (rows.empty() || buckets.empty())
    {
        return;
    }

    // Looked up once for all rows, because finding the ranks of a column takes a lock and a text lookup.
    const std::vector<LogLevel> *ranks = table.LevelRankCache(levelColumn);
    const auto levelOf = [&](size_t row) {
        if (ranks == nullptr)
        {
            return LogLevel::Unknown;
        }
        const std::optional<EnumValueId> id = table.EnumValueIdAt(row, levelColumn);
        return id.has_value() && static_cast<size_t>(*id) < ranks->size() ? (*ranks)[static_cast<size_t>(*id)]
                                                                          : LogLevel::Unknown;
    };
    // The first position that belongs to a bucket: the bucket times n / m, rounded up.
    const auto firstPosition = [&](size_t bucket) {
        return ((bucket * rows.size()) + buckets.size() - 1) / buckets.size();
    };

    // The work is divided by bucket, not by row, so that no two threads write to the same bucket.
    const size_t bucketsPerTask = std::max<size_t>(1, buckets.size() * MIN_ROWS_PER_TASK / rows.size());
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, buckets.size(), bucketsPerTask), [&](const tbb::blocked_range<size_t> &range) {
            for (size_t bucket = range.begin(); bucket != range.end(); ++bucket)
            {
                LevelBucket counts;
                const size_t end = firstPosition(bucket + 1);
                for (size_t position = firstPosition(bucket); position != end; ++position)
                {
                    ++counts.counts[static_cast<size_t>(levelOf(rows[position]))];
                }
                buckets[bucket] = counts;
            }
        }
    );
}

} // namespace loglib
