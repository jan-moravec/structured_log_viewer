#include "loglib/query/level_counts.hpp"

#include "loglib/core/enum_dictionary.hpp"
#include "loglib/core/log_level.hpp"
#include "loglib/core/log_value.hpp"
#include "loglib/query/time_histogram.hpp"
#include "loglib/table/log_table.hpp"

#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/enumerable_thread_specific.h>
#include <oneapi/tbb/parallel_for.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace loglib
{

namespace
{

/** Rows below this count are not worth handing to another thread. */
constexpr size_t MIN_ROWS_PER_TASK = 8192;

/** Each thread counts into buckets of its own. With more buckets than this, adding them up takes longer than it saves.
 */
constexpr size_t MAX_BUCKETS_PER_THREAD = 65'536;

/** Reads the levels of a column. Finding the ranks takes a lock and a text lookup, so it is done once for all rows. */
class LevelReader
{
public:
    LevelReader(const LogTable &table, size_t column)
        : mTable(&table), mColumn(column), mRanks(table.LevelRankCache(column))
    {
    }

    [[nodiscard]] LogLevel LevelOf(size_t row) const
    {
        if (mRanks == nullptr)
        {
            return LogLevel::Unknown;
        }
        const std::optional<EnumValueId> id = mTable->EnumValueIdAt(row, mColumn);
        return id.has_value() && static_cast<size_t>(*id) < mRanks->size() ? (*mRanks)[static_cast<size_t>(*id)]
                                                                           : LogLevel::Unknown;
    }

private:
    const LogTable *mTable;
    size_t mColumn;
    const std::vector<LogLevel> *mRanks;
};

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

    const LevelReader levels(table, levelColumn);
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
                    ++counts.counts[static_cast<size_t>(levels.LevelOf(rows[position]))];
                }
                buckets[bucket] = counts;
            }
        }
    );
}

void AddLevelCountsByTime(
    const LogTable &table,
    size_t timeColumn,
    size_t levelColumn,
    std::span<const size_t> rows,
    const TimeHistogram &axis,
    std::span<LevelBucket> buckets
)
{
    if (rows.empty() || buckets.empty())
    {
        return;
    }
    const LevelReader levels(table, levelColumn);
    const auto addRows = [&](size_t begin, size_t end, std::span<LevelBucket> counts) {
        for (size_t position = begin; position != end; ++position)
        {
            const size_t row = rows[position];
            const std::optional<int64_t> time = AsEpochMicroseconds(table.ValueAt(row, timeColumn));
            if (!time.has_value())
            {
                continue;
            }
            const TimeStamp timestamp{std::chrono::microseconds{*time}};
            const size_t nearest = timestamp < axis.Origin() ? 0 : counts.size() - 1;
            const size_t bucket = std::min(axis.BucketOf(timestamp).value_or(nearest), counts.size() - 1);
            ++counts[bucket].counts[static_cast<size_t>(levels.LevelOf(row))];
        }
    };
    if (rows.size() <= MIN_ROWS_PER_TASK || buckets.size() > MAX_BUCKETS_PER_THREAD)
    {
        addRows(0, rows.size(), buckets);
        return;
    }

    tbb::enumerable_thread_specific<std::vector<LevelBucket>> perThread(buckets.size());
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, rows.size(), MIN_ROWS_PER_TASK),
        [&](const tbb::blocked_range<size_t> &range) { addRows(range.begin(), range.end(), perThread.local()); }
    );
    for (const std::vector<LevelBucket> &counted : perThread)
    {
        for (size_t bucket = 0; bucket < buckets.size(); ++bucket)
        {
            std::ranges::transform(
                buckets[bucket].counts, counted[bucket].counts, buckets[bucket].counts.begin(), std::plus<>{}
            );
        }
    }
}

} // namespace loglib
