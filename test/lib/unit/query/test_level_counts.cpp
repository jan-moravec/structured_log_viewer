#include <loglib_test/tables.hpp>

#include <loglib/core/key_index.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/query/level_counts.hpp>
#include <loglib/query/time_histogram.hpp>
#include <loglib/table/log_table.hpp>

#include <catch2/catch_all.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <ranges>
#include <span>
#include <string>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** The buckets that counting the rows one by one gives, to compare the parallel scan with. */
std::vector<LevelBucket> CountOneByOne(
    const LogTable &table, size_t column, std::span<const size_t> rows, size_t bucketCount
)
{
    std::vector<LevelBucket> buckets(bucketCount);
    for (size_t position = 0; position < rows.size(); ++position)
    {
        const LogLevel level = table.LevelAt(rows[position], column).value_or(LogLevel::Unknown);
        ++buckets[position * bucketCount / rows.size()].counts[static_cast<size_t>(level)];
    }
    return buckets;
}

void CheckSameCounts(const std::vector<LevelBucket> &actual, const std::vector<LevelBucket> &expected)
{
    REQUIRE(actual.size() == expected.size());
    for (size_t bucket = 0; bucket < expected.size(); ++bucket)
    {
        INFO("bucket " << bucket);
        CHECK(actual[bucket].counts == expected[bucket].counts);
    }
}

/** Fills the level column with seven values in turn, so that every bucket gets a different mix. */
void FillLevels(TableWithSource &fixture, size_t rowCount)
{
    AppendFixtureBatch(
        fixture.table,
        BuildEnumBatch(
            fixture.table.Keys(),
            *fixture.source,
            "level",
            {"info", "info", "warn", "error", "info", "debug", "info"},
            1,
            rowCount,
            true
        )
    );
    REQUIRE(fixture.table.RowCount() == rowCount);
    REQUIRE(fixture.table.LevelAt(2, 0) == LogLevel::Warn);
}

std::vector<size_t> AllRows(const LogTable &table)
{
    std::vector<size_t> rows(table.RowCount());
    std::iota(rows.begin(), rows.end(), size_t{0});
    return rows;
}

} // namespace

TEST_CASE("CountLevelsByPosition gives each bucket an equal share of the rows", "[level_counts]")
{
    TableWithSource fixture;
    FillLevels(fixture, 7);

    // Seven rows in three buckets: 0 to 2, 3 to 4 and 5 to 6.
    std::vector<LevelBucket> buckets(3);
    CountLevelsByPosition(fixture.table, 0, AllRows(fixture.table), buckets);

    CHECK(buckets[0].counts[static_cast<size_t>(LogLevel::Info)] == 2);
    CHECK(buckets[0].counts[static_cast<size_t>(LogLevel::Warn)] == 1);
    CHECK(buckets[0].Total() == 3);
    CHECK(buckets[1].counts[static_cast<size_t>(LogLevel::Error)] == 1);
    CHECK(buckets[1].Total() == 2);
    CHECK(buckets[2].counts[static_cast<size_t>(LogLevel::Debug)] == 1);
    CHECK(buckets[2].Total() == 2);
}

TEST_CASE("CountLevelsByPosition agrees with counting one row at a time", "[level_counts]")
{
    // Enough rows for several tasks, and bucket counts that do not divide them evenly.
    TableWithSource fixture;
    FillLevels(fixture, 60'011);
    std::vector<size_t> rows = AllRows(fixture.table);
    const size_t bucketCount = GENERATE(size_t{1}, size_t{3}, size_t{997}, size_t{70'000});
    CAPTURE(bucketCount);

    std::vector<LevelBucket> buckets(bucketCount);
    CountLevelsByPosition(fixture.table, 0, rows, buckets);
    CheckSameCounts(buckets, CountOneByOne(fixture.table, 0, rows, bucketCount));

    // A view that shows part of the rows, newest first.
    rows.resize(rows.size() / 2);
    std::ranges::reverse(rows);
    CountLevelsByPosition(fixture.table, 0, rows, buckets);
    CheckSameCounts(buckets, CountOneByOne(fixture.table, 0, rows, bucketCount));
}

TEST_CASE("CountLevelsByPosition counts rows without a level as Unknown", "[level_counts]")
{
    TableWithSource fixture;
    FillLevels(fixture, 6);
    constexpr size_t MISSING = std::numeric_limits<size_t>::max();
    std::vector<LevelBucket> buckets(1);

    // The column does not exist.
    CountLevelsByPosition(fixture.table, MISSING, AllRows(fixture.table), buckets);
    CHECK(buckets[0].counts[static_cast<size_t>(LogLevel::Unknown)] == 6);
    CHECK(buckets[0].Total() == 6);

    // The row does not exist.
    const std::vector<size_t> rows = {2, 6};
    CountLevelsByPosition(fixture.table, 0, rows, buckets);
    CHECK(buckets[0].counts[static_cast<size_t>(LogLevel::Warn)] == 1);
    CHECK(buckets[0].counts[static_cast<size_t>(LogLevel::Unknown)] == 1);
    CHECK(buckets[0].Total() == 2);
}

TEST_CASE("CountLevelsByPosition clears the buckets when there are no rows", "[level_counts]")
{
    TableWithSource fixture;
    FillLevels(fixture, 6);
    std::vector<LevelBucket> buckets(2);
    CountLevelsByPosition(fixture.table, 0, AllRows(fixture.table), buckets);
    REQUIRE(buckets[0].Total() == 3);

    CountLevelsByPosition(fixture.table, 0, {}, buckets);
    CHECK(buckets[0].Total() == 0);
    CHECK(buckets[1].Total() == 0);
}
