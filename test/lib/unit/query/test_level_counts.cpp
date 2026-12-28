#include <loglib_test/tables.hpp>

#include <loglib/config/column.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/query/level_counts.hpp>
#include <loglib/query/time_histogram.hpp>
#include <loglib/table/log_table.hpp>

#include <catch2/catch_all.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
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

/** A table with a time and a level for each row. A row without a time has an empty cell. */
void FillTimes(TableWithSource &fixture, const std::vector<std::optional<int>> &seconds)
{
    const std::vector<std::string> levels = {"info", "error", "warn"};
    std::vector<std::vector<std::pair<std::string, LogValue>>> lines;
    for (size_t row = 0; row < seconds.size(); ++row)
    {
        auto &line = lines.emplace_back();
        if (seconds[row].has_value())
        {
            line.emplace_back("time", TimeStamp{std::chrono::seconds{*seconds[row]}});
        }
        line.emplace_back("level", levels[row % levels.size()]);
    }
    fixture.table.AppendBatch(BuildRowBatch(fixture.table.Keys(), *fixture.source, lines, 0, 1));
    REQUIRE(fixture.table.RowCount() == seconds.size());
    REQUIRE(fixture.table.LevelAt(1, 1) == LogLevel::Error);
}

std::vector<Column> TimeAndLevel()
{
    return {
        {.header = "time", .keys = {"time"}, .printFormat = "{:%FT%T}", .type = ColumnType::Time},
        {.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Enumeration},
    };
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

TEST_CASE("AddLevelCountsByTime counts rows on the axis of a histogram", "[level_counts]")
{
    TableWithSource fixture(TimeAndLevel());
    FillTimes(fixture, {100, 101, 101, std::nullopt, 103, 90, 200});
    TimeHistogram axis(HistogramBucketSize::OneSecond);
    axis.AddRow(TimeStamp{std::chrono::seconds{100}}, LogLevel::Info);
    axis.AddRow(TimeStamp{std::chrono::seconds{103}}, LogLevel::Info);

    std::vector<LevelBucket> buckets(axis.Buckets().size());
    REQUIRE(buckets.size() == 4);
    AddLevelCountsByTime(fixture.table, 0, 1, std::vector<size_t>{0, 1, 2, 3}, axis, buckets);
    CHECK(buckets[0].counts[static_cast<size_t>(LogLevel::Info)] == 1);
    CHECK(buckets[1].counts[static_cast<size_t>(LogLevel::Error)] == 1);
    CHECK(buckets[1].counts[static_cast<size_t>(LogLevel::Warn)] == 1);
    CHECK(buckets[2].Total() == 0);
    // The row without a time is in no bucket.
    CHECK(buckets[0].Total() + buckets[1].Total() + buckets[3].Total() == 3);

    // Later rows are added, and those outside the axis go to its ends.
    AddLevelCountsByTime(fixture.table, 0, 1, std::vector<size_t>{4, 5, 6}, axis, buckets);
    CHECK(buckets[0].Total() == 2);
    CHECK(buckets[1].Total() == 2);
    CHECK(buckets[3].Total() == 2);
}

TEST_CASE("AddLevelCountsByTime agrees with a histogram of the same rows", "[level_counts]")
{
    // Enough rows for several tasks, in no particular order.
    constexpr size_t ROWS = 60'011;
    constexpr size_t SPAN_SECONDS = 5'000;
    std::vector<std::optional<int>> seconds(ROWS);
    for (size_t row = 0; row < ROWS; ++row)
    {
        seconds[row] = static_cast<int>(row * 7'919 % SPAN_SECONDS);
    }
    TableWithSource fixture(TimeAndLevel());
    FillTimes(fixture, seconds);
    TimeHistogram expected(HistogramBucketSize::TenSeconds);
    for (size_t row = 0; row < ROWS; ++row)
    {
        expected.AddRow(
            TimeStamp{std::chrono::seconds{*seconds[row]}}, fixture.table.LevelAt(row, 1).value_or(LogLevel::Unknown)
        );
    }

    std::vector<LevelBucket> buckets(expected.Buckets().size());
    AddLevelCountsByTime(fixture.table, 0, 1, AllRows(fixture.table), expected, buckets);
    CheckSameCounts(buckets, {expected.Buckets().begin(), expected.Buckets().end()});
}
