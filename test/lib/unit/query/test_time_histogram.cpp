#include <loglib/core/log_level.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/query/time_histogram.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

using namespace loglib;
using namespace std::chrono_literals;

namespace
{

/** 2026-01-01T00:00:00Z. The fixtures are relative to it, so the tests do not depend on the time zone. */
constexpr TimeStamp Base()
{
    constexpr auto EPOCH_SECONDS = std::chrono::seconds{1767225600};
    return TimeStamp{std::chrono::duration_cast<std::chrono::microseconds>(EPOCH_SECONDS)};
}

TimeStamp At(TimeStamp base, std::chrono::microseconds offset)
{
    return base + offset;
}

} // namespace

TEST_CASE("HistogramBucketSizeLabel is defined for every rung", "[time_histogram]")
{
    CHECK(HistogramBucketSizeLabel(HistogramBucketSize::OneSecond) == "1 s");
    CHECK(HistogramBucketSizeLabel(HistogramBucketSize::TenSeconds) == "10 s");
    CHECK(HistogramBucketSizeLabel(HistogramBucketSize::OneMinute) == "1 min");
    CHECK(HistogramBucketSizeLabel(HistogramBucketSize::TenMinutes) == "10 min");
    CHECK(HistogramBucketSizeLabel(HistogramBucketSize::OneHour) == "1 h");
    CHECK(HistogramBucketSizeLabel(HistogramBucketSize::OneDay) == "1 d");
}

TEST_CASE("HistogramBucketWidth matches the ladder", "[time_histogram]")
{
    CHECK(HistogramBucketWidth(HistogramBucketSize::OneSecond) == std::chrono::seconds{1});
    CHECK(HistogramBucketWidth(HistogramBucketSize::TenSeconds) == std::chrono::seconds{10});
    CHECK(HistogramBucketWidth(HistogramBucketSize::OneMinute) == std::chrono::minutes{1});
    CHECK(HistogramBucketWidth(HistogramBucketSize::TenMinutes) == std::chrono::minutes{10});
    CHECK(HistogramBucketWidth(HistogramBucketSize::OneHour) == std::chrono::hours{1});
    CHECK(HistogramBucketWidth(HistogramBucketSize::OneDay) == std::chrono::hours{24});
}

TEST_CASE("TimeHistogram is empty on construction", "[time_histogram]")
{
    const TimeHistogram index;
    CHECK(index.Empty());
    CHECK(index.Buckets().empty());
    CHECK(index.TotalRowCount() == 0);
    CHECK(index.BucketSize() == HistogramBucketSize::OneMinute);
    CHECK_FALSE(index.MinTimestamp().has_value());
    CHECK_FALSE(index.MaxTimestamp().has_value());
}

TEST_CASE("MinTimestamp / MaxTimestamp track the precise observed range", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::TenMinutes};
    // The range is that of the first and last row, not of the buckets around them.
    const auto firstTs = At(Base(), 15s);
    const auto lastTs = At(Base(), 45s);
    index.AddRow(firstTs, LogLevel::Info);
    index.AddRow(lastTs, LogLevel::Warn);

    REQUIRE(index.MinTimestamp().has_value());
    REQUIRE(index.MaxTimestamp().has_value());
    CHECK(*index.MinTimestamp() == firstTs);
    CHECK(*index.MaxTimestamp() == lastTs);

    // Reset clears the range along with the buckets.
    index.Reset();
    CHECK_FALSE(index.MinTimestamp().has_value());
    CHECK_FALSE(index.MaxTimestamp().has_value());
}

TEST_CASE("MinTimestamp / MaxTimestamp survive out-of-order backfill", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::OneMinute};
    const auto later = At(Base(), std::chrono::minutes{2});
    const auto earlier = Base();
    index.AddRow(later, LogLevel::Info);
    // Out-of-order row must both shift the origin and refresh min.
    index.AddRow(earlier, LogLevel::Error);
    REQUIRE(index.MinTimestamp().has_value());
    REQUIRE(index.MaxTimestamp().has_value());
    CHECK(*index.MinTimestamp() == earlier);
    CHECK(*index.MaxTimestamp() == later);
}

TEST_CASE("AddRow anchors origin at the truncated first timestamp", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::OneMinute};
    const TimeStamp firstTs = At(Base(), 42s + 500ms);

    index.AddRow(firstTs, LogLevel::Info);
    CHECK(index.Buckets().size() == 1);
    CHECK(index.TotalRowCount() == 1);
    // Origin is truncated to the enclosing bucket boundary.
    CHECK(index.Origin() == Base());
    CHECK(index.BucketStart(0) == Base());
    CHECK(index.BucketEnd(0) == Base() + std::chrono::minutes{1});
    CHECK(index.Buckets()[0].counts[static_cast<size_t>(LogLevel::Info)] == 1);
    CHECK(index.Buckets()[0].Total() == 1);
}

TEST_CASE("AddRow counts by level slot", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::OneMinute};
    index.AddRow(Base(), LogLevel::Info);
    index.AddRow(Base() + 15s, LogLevel::Error);
    index.AddRow(Base() + 30s, LogLevel::Error);
    index.AddRow(Base() + 45s, LogLevel::Unknown);

    REQUIRE(index.Buckets().size() == 1);
    const auto &b = index.Buckets()[0];
    CHECK(b.counts[static_cast<size_t>(LogLevel::Info)] == 1);
    CHECK(b.counts[static_cast<size_t>(LogLevel::Error)] == 2);
    CHECK(b.counts[static_cast<size_t>(LogLevel::Unknown)] == 1);
    CHECK(b.Total() == 4);
    CHECK(index.TotalRowCount() == 4);
}

TEST_CASE("AddRow extends the vector for later buckets", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::OneMinute};
    index.AddRow(Base(), LogLevel::Info);
    index.AddRow(Base() + std::chrono::minutes{3}, LogLevel::Warn);

    REQUIRE(index.Buckets().size() == 4);
    CHECK(index.Buckets()[0].Total() == 1);
    CHECK(index.Buckets()[1].Total() == 0);
    CHECK(index.Buckets()[2].Total() == 0);
    CHECK(index.Buckets()[3].counts[static_cast<size_t>(LogLevel::Warn)] == 1);
    CHECK(index.TotalRowCount() == 2);
}

TEST_CASE("AddRow shifts and rebases origin on out-of-order backfill", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::OneMinute};
    index.AddRow(Base() + std::chrono::minutes{2}, LogLevel::Info);
    // Earlier row — must not lose its contribution.
    index.AddRow(Base(), LogLevel::Error);

    CHECK(index.Origin() == Base());
    REQUIRE(index.Buckets().size() == 3);
    CHECK(index.Buckets()[0].counts[static_cast<size_t>(LogLevel::Error)] == 1);
    CHECK(index.Buckets()[1].Total() == 0);
    CHECK(index.Buckets()[2].counts[static_cast<size_t>(LogLevel::Info)] == 1);
    CHECK(index.TotalRowCount() == 2);
}

TEST_CASE("BucketOf returns nullopt outside range", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::OneMinute};
    CHECK(index.BucketOf(Base()) == std::nullopt);

    index.AddRow(Base() + std::chrono::minutes{1}, LogLevel::Info);
    // Origin is 00:01:00; single bucket [00:01:00, 00:02:00).
    CHECK(index.BucketOf(Base() + std::chrono::minutes{1}) == std::optional<size_t>{0});
    CHECK(index.BucketOf(Base() + std::chrono::minutes{1} + 30s) == std::optional<size_t>{0});
    CHECK(index.BucketOf(Base()) == std::nullopt);
    CHECK(index.BucketOf(Base() + std::chrono::minutes{2}) == std::nullopt);
}

TEST_CASE("Reset drops buckets but keeps bucket size", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::TenSeconds};
    index.AddRow(Base(), LogLevel::Info);
    index.Reset();
    CHECK(index.Empty());
    CHECK(index.TotalRowCount() == 0);
    CHECK(index.BucketSize() == HistogramBucketSize::TenSeconds);
}

TEST_CASE("SetBucketSize resets on change and is a no-op on same rung", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::OneMinute};
    index.AddRow(Base(), LogLevel::Info);

    // No-op on same size.
    index.SetBucketSize(HistogramBucketSize::OneMinute);
    CHECK(index.Buckets().size() == 1);
    CHECK(index.TotalRowCount() == 1);

    // Change resets and preserves the new rung.
    index.SetBucketSize(HistogramBucketSize::TenSeconds);
    CHECK(index.Empty());
    CHECK(index.BucketSize() == HistogramBucketSize::TenSeconds);
}

TEST_CASE("AutoBucketSize picks the coarsest rung under budget", "[time_histogram]")
{
    SECTION("Under 500 seconds -> OneSecond")
    {
        CHECK(TimeHistogram::AutoBucketSize(Base(), Base() + 60s) == HistogramBucketSize::OneSecond);
    }
    SECTION("~1 hour of data -> TenSeconds or OneMinute depending on budget")
    {
        // An hour is 360 buckets of ten seconds, under the limit, and the finest size that fits wins.
        CHECK(TimeHistogram::AutoBucketSize(Base(), Base() + std::chrono::hours{1}) == HistogramBucketSize::TenSeconds);
    }
    SECTION("A full day -> TenMinutes is the coarsest that fits 500")
    {
        // A day is too many buckets of one minute and fits in buckets of ten minutes.
        CHECK(
            TimeHistogram::AutoBucketSize(Base(), Base() + std::chrono::hours{24}) == HistogramBucketSize::TenMinutes
        );
    }
    SECTION("A month -> OneDay")
    {
        const auto month = std::chrono::hours{24 * 31};
        CHECK(TimeHistogram::AutoBucketSize(Base(), Base() + month) == HistogramBucketSize::OneDay);
    }
    SECTION("Degenerate zero-width range -> OneSecond")
    {
        CHECK(TimeHistogram::AutoBucketSize(Base(), Base()) == HistogramBucketSize::OneSecond);
    }
    SECTION("Swapped inputs are normalised")
    {
        CHECK(TimeHistogram::AutoBucketSize(Base() + std::chrono::hours{1}, Base()) == HistogramBucketSize::TenSeconds);
    }
}

TEST_CASE("TruncateToBucket floors correctly at day boundaries", "[time_histogram]")
{
    // A moment 2 h 34 min into the day truncates back to midnight for OneDay.
    const auto midnight = Base();
    const auto offset = std::chrono::hours{2} + std::chrono::minutes{34};
    CHECK(TimeHistogram::TruncateToBucket(midnight + offset, HistogramBucketSize::OneDay) == midnight);
    CHECK(
        TimeHistogram::TruncateToBucket(midnight + offset, HistogramBucketSize::OneHour) ==
        midnight + std::chrono::hours{2}
    );
}

TEST_CASE("TimeHistogram handles 100k dense rows quickly", "[time_histogram]")
{
    TimeHistogram index{HistogramBucketSize::OneSecond};

    // 100,000 rows across 60 seconds. Deterministic level cycle.
    constexpr int ROWS = 100000;
    constexpr std::array<LogLevel, 6> LEVEL_CYCLE = {
        LogLevel::Info,
        LogLevel::Debug,
        LogLevel::Warn,
        LogLevel::Error,
        LogLevel::Trace,
        LogLevel::Info,
    };
    const auto step = std::chrono::microseconds{60'000'000 / ROWS};
    for (int i = 0; i < ROWS; ++i)
    {
        index.AddRow(Base() + step * i, LEVEL_CYCLE[i % LEVEL_CYCLE.size()]);
    }
    CHECK(index.TotalRowCount() == ROWS);
    // 60 buckets at 1s each covering the 60 s span (plus fencepost).
    CHECK(index.Buckets().size() >= 60);
    CHECK(index.Buckets().size() <= 61);
}

TEST_CASE("An outlier timestamp widens histogram buckets instead of allocating", "[time_histogram]")
{
    const auto at = [](int64_t seconds) { return TimeStamp{std::chrono::seconds{seconds}}; };
    constexpr int64_t YEAR = 31'536'000;
    constexpr int64_t BASE = 56 * YEAR;

    TimeHistogram index(HistogramBucketSize::OneSecond);
    index.AddRow(at(BASE), LogLevel::Info);
    index.AddRow(at(BASE + 1), LogLevel::Warn);
    CHECK(index.BucketSize() == HistogramBucketSize::OneSecond);

    index.AddRow(at(BASE + (2 * YEAR)), LogLevel::Error);
    CHECK(index.BucketSize() != HistogramBucketSize::OneSecond);
    CHECK(index.Buckets().size() <= HISTOGRAM_MAX_BUCKETS);
    CHECK(index.TotalRowCount() == 3);
    uint64_t total = 0;
    for (const LevelBucket &bucket : index.Buckets())
    {
        total += bucket.Total();
    }
    CHECK(total == 3);
    CHECK(index.Buckets().front().counts[static_cast<size_t>(LogLevel::Warn)] == 1);

    // Backward outliers widen too, and the rung stops at one day.
    index.AddRow(at(-1000 * YEAR), LogLevel::Info);
    index.AddRow(at(100000 * YEAR), LogLevel::Info);
    CHECK(index.BucketSize() == HistogramBucketSize::OneDay);
    CHECK(index.Buckets().size() <= HISTOGRAM_MAX_BUCKETS);
    total = 0;
    for (const LevelBucket &bucket : index.Buckets())
    {
        total += bucket.Total();
    }
    CHECK(total == 5);
}

TEST_CASE("Times before 1970 fall into the bucket that starts before them", "[time_histogram]")
{
    const TimeStamp beforeEpoch{-1us};
    CHECK(TimeHistogram::TruncateToBucket(beforeEpoch, HistogramBucketSize::OneSecond) == TimeStamp{-1s});

    TimeHistogram index{HistogramBucketSize::OneSecond};
    index.AddRow(beforeEpoch, LogLevel::Info);
    index.AddRow(TimeStamp{1us}, LogLevel::Info);
    CHECK(index.Buckets().size() == 2);
    CHECK(index.TotalRowCount() == 2);
}

TEST_CASE("A bucket budget of zero or less gives the widest bucket", "[time_histogram]")
{
    for (const int budget : {0, -1})
    {
        CAPTURE(budget);
        CHECK(TimeHistogram::AutoBucketSize(Base(), Base() + 1min, budget) == HistogramBucketSize::OneDay);
    }
}
