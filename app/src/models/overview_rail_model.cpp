#include "models/overview_rail_model.hpp"

#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/query/level_counts.hpp>
#include <loglib/query/time_histogram.hpp>
#include <loglib/table/log_table.hpp>

#include <QAbstractItemModel>
#include <QModelIndex>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace
{

/**
 * The wait before a rebuild in milliseconds, the same as in the histogram. Many inserted rows then cause one pass over
 * all rows.
 */
constexpr int REBUILD_COALESCE_MS = 50;

/** How severe each level is, to decide between equally common ones. Indexed by LogLevel. */
constexpr std::array<int, loglib::CANONICAL_LEVEL_COUNT + 1> LEVEL_SEVERITY_RANK = {
    0, // Unknown
    1, // Trace
    2, // Debug
    3, // Info
    4, // Warn
    5, // Error
    6, // Fatal
};

} // namespace

OverviewRailModel::OverviewRailModel(
    LogFilterModel *proxyModel, LogModel *sourceModel, AnchorManager *anchors, QObject *parent
)
    : QObject(parent), mProxyModel(proxyModel), mSourceModel(sourceModel), mAnchors(anchors)
{
    mRebuildTimer = new QTimer(this);
    mRebuildTimer->setSingleShot(true);
    mRebuildTimer->setInterval(REBUILD_COALESCE_MS);
    connect(mRebuildTimer, &QTimer::timeout, this, &OverviewRailModel::OnRebuildTimeout);

    if (mProxyModel != nullptr)
    {
        connect(mProxyModel, &QAbstractItemModel::rowsInserted, this, &OverviewRailModel::OnRowsInserted);
        connect(mProxyModel, &QAbstractItemModel::rowsRemoved, this, &OverviewRailModel::OnRowsRemoved);
        connect(mProxyModel, &QAbstractItemModel::modelReset, this, &OverviewRailModel::OnModelReset);
        // LogFilterModel announces a new filter or sort order as a changed layout.
        connect(mProxyModel, &QAbstractItemModel::layoutChanged, this, &OverviewRailModel::OnLayoutChanged);
        // Column shape changes may move the level column even
        // when no rows insert.
        connect(mProxyModel, &QAbstractItemModel::columnsMoved, this, &OverviewRailModel::OnColumnsChanged);
        connect(mProxyModel, &QAbstractItemModel::columnsInserted, this, &OverviewRailModel::OnColumnsChanged);
        connect(mProxyModel, &QAbstractItemModel::columnsRemoved, this, &OverviewRailModel::OnColumnsChanged);
    }

    if (mSourceModel != nullptr)
    {
        // A column can become the level column or stop being it, and then the rows need another count. A dictionary
        // that only grew cannot do that, and it happens in many batches of a wide log, so skip it.
        connect(mSourceModel, &LogModel::enumColumnsChanged, this, [this](EnumColumnsChangeReason reason, int) {
            if (reason == EnumColumnsChangeReason::Grew)
            {
                return;
            }
            OnEnumColumnsChanged();
        });
    }

    if (mAnchors != nullptr)
    {
        connect(mAnchors, &AnchorManager::anchorChanged, this, &OverviewRailModel::OnAnchorChanged);
        connect(mAnchors, &AnchorManager::anchorsReset, this, &OverviewRailModel::OnAnchorsReset);
    }

    // Prime the cached column index and bucket vector.
    mLevelColumnIndex = ComputeLevelColumnIndex();
}

void OverviewRailModel::SetBucketCount(std::size_t nBuckets)
{
    if (mBuckets.size() == nBuckets)
    {
        return;
    }
    // Track whether the previous state had anything the widget
    // could have painted. Dropping to zero from an already-empty
    // state means no repaint is needed downstream.
    const bool preStateHadContent =
        !mBuckets.empty() && (mProxyRowCount > 0 || mBucketedMatchCount > 0 || mAnchorBucketBitsSet > 0);

    mBuckets.assign(nBuckets, Bucket{});
    // Supersede any in-flight coalesced rebuild; the sync one
    // below is fresher.
    if (mRebuildTimer != nullptr && mRebuildTimer->isActive())
    {
        mRebuildTimer->stop();
    }
    // Count now, because the widget paints next. With zero buckets this returns at once, which keeps a hidden rail
    // cheap.
    RebuildInternal();
    if (nBuckets != 0 || preStateHadContent)
    {
        emit bucketsChanged();
    }
}

void OverviewRailModel::SetMatchProxyRows(std::vector<int> proxyRows)
{
    mMatchProxyRows = std::move(proxyRows);
    // Row-list path owns match state; drop the durable bucket
    // counts so a later rebuild can't re-apply a stale fold.
    mMatchBucketCounts.clear();
    mMatchBucketTotal = 0;
    // FoldMatchTicksIntoBuckets counts every entry, so remove duplicates.
    std::sort(mMatchProxyRows.begin(), mMatchProxyRows.end());
    mMatchProxyRows.erase(std::unique(mMatchProxyRows.begin(), mMatchProxyRows.end()), mMatchProxyRows.end());
    // Read the number of rows again. The last count can be older than the search, and the matches at the end would land
    // in the wrong bucket or be lost.
    if (mProxyModel != nullptr)
    {
        mProxyRowCount = mProxyModel->rowCount();
    }
    RefreshMatchTicks();
    // The levels and anchors are the same, so bucketsChanged would only cause a second repaint.
    emit matchesChanged();
}

void OverviewRailModel::SetMatchBucketCounts(std::vector<uint32_t> perBucketCounts, uint32_t totalMatches)
{
    // Size mismatch → rail resized between the caller computing
    // counts and this call landing. Drop the update; the resize
    // triggers its own rebuild and the next find debounce
    // recomputes. Validate BEFORE mutating so a dropped update
    // leaves the model untouched.
    if (perBucketCounts.size() != mBuckets.size())
    {
        return;
    }
    // The caller searched the rows of now, so use their number, as in SetMatchProxyRows.
    if (mProxyModel != nullptr)
    {
        mProxyRowCount = mProxyModel->rowCount();
    }
    // Drop the rows, or a rebuild would count both. Keep the counts for the next rebuild.
    mMatchProxyRows.clear();
    mMatchBucketCounts = std::move(perBucketCounts);
    mMatchBucketTotal = totalMatches;
    ApplyStoredMatchBucketCounts();
    emit matchesChanged();
}

void OverviewRailModel::Rebuild()
{
    ScheduleRebuild();
}

void OverviewRailModel::RebuildNow()
{
    if (mRebuildTimer != nullptr && mRebuildTimer->isActive())
    {
        mRebuildTimer->stop();
    }
    RebuildInternal();
    emit bucketsChanged();
}

loglib::LogLevel OverviewRailModel::DominantLevel(std::size_t bucket) const noexcept
{
    if (bucket >= mBuckets.size())
    {
        return loglib::LogLevel::Unknown;
    }
    const auto &counts = mBuckets[bucket].levels.counts;
    // Majority-count level, tie-broken by severity. Retained for
    // callers that want a single color per bucket; the widget's
    // paint pass instead stacks per-level segments so rare
    // high-severity anomalies stay visible.
    std::size_t bestSlot = 0;
    uint32_t bestCount = 0;
    int bestSeverity = -1;
    for (std::size_t i = 0; i < counts.size(); ++i)
    {
        const uint32_t count = counts[i];
        if (count == 0)
        {
            continue;
        }
        const int severity = LEVEL_SEVERITY_RANK[i];
        if (count > bestCount || (count == bestCount && severity > bestSeverity))
        {
            bestSlot = i;
            bestCount = count;
            bestSeverity = severity;
        }
    }
    return static_cast<loglib::LogLevel>(bestSlot);
}

int OverviewRailModel::FirstProxyRowInBucket(std::size_t bucket) const noexcept
{
    if (mProxyRowCount <= 0 || mBuckets.empty() || bucket >= mBuckets.size())
    {
        return -1;
    }
    // A row lies in bucket row * N / M, so the first row of a bucket is that quotient the other way round, rounded up.
    const std::size_t nBuckets = mBuckets.size();
    const long long numerator = static_cast<long long>(bucket) * static_cast<long long>(mProxyRowCount);
    long long firstRow = (numerator + static_cast<long long>(nBuckets) - 1) / static_cast<long long>(nBuckets);
    firstRow = std::clamp<long long>(firstRow, 0, mProxyRowCount - 1);
    return static_cast<int>(firstRow);
}

int OverviewRailModel::ProxyRowForYPixel(int y, int railHeight) const noexcept
{
    if (mProxyRowCount <= 0)
    {
        return -1;
    }
    if (railHeight <= 0)
    {
        return 0;
    }
    // Calculate the row from the pixel and not from the bucket. A bucket can hold many rows, and dragging would jump
    // from one to the next.
    const int clampedY = std::clamp(y, 0, railHeight - 1);
    const long long row = (static_cast<long long>(clampedY) * static_cast<long long>(mProxyRowCount)) /
                          static_cast<long long>(railHeight);
    return static_cast<int>(std::clamp<long long>(row, 0, mProxyRowCount - 1));
}

void OverviewRailModel::OnRowsInserted(const QModelIndex & /*parent*/, int /*first*/, int /*last*/)
{
    // The range is not used, because Rebuild counts everything.
    Rebuild();
}

void OverviewRailModel::OnRowsRemoved(const QModelIndex & /*parent*/, int /*first*/, int /*last*/)
{
    Rebuild();
}

void OverviewRailModel::OnModelReset()
{
    mLevelColumnIndex = ComputeLevelColumnIndex();
    Rebuild();
}

void OverviewRailModel::OnLayoutChanged()
{
    Rebuild();
}

void OverviewRailModel::OnColumnsChanged()
{
    const int fresh = ComputeLevelColumnIndex();
    if (fresh == mLevelColumnIndex)
    {
        return;
    }
    mLevelColumnIndex = fresh;
    Rebuild();
}

void OverviewRailModel::OnEnumColumnsChanged()
{
    const int fresh = ComputeLevelColumnIndex();
    if (fresh == mLevelColumnIndex)
    {
        // Unrelated column changed; skip the rebuild.
        return;
    }
    mLevelColumnIndex = fresh;
    Rebuild();
}

void OverviewRailModel::OnAnchorChanged(const AnchorManager::Key & /*key*/)
{
    // Anchor edits are user-driven and rare, so rebuild in bulk
    // rather than fold per key. A targeted fold would need a
    // source-row → proxy-row inverse mapping we don't maintain;
    // the worst case is the same O(rowCount).
    Rebuild();
}

void OverviewRailModel::OnAnchorsReset()
{
    Rebuild();
}

void OverviewRailModel::RebuildInternal()
{
    const std::size_t previousBitsSet = mAnchorBucketBitsSet;

    // Zero everything except the vector capacity.
    for (auto &bucket : mBuckets)
    {
        bucket.levels.counts.fill(0);
        bucket.matchCount = 0;
        bucket.anchorSlots.reset();
    }
    mAnchorBucketBitsSet = 0;
    mBucketedMatchCount = 0;

    if (mProxyModel == nullptr || mSourceModel == nullptr)
    {
        // The proxy is gone. The buckets are already empty.
        mProxyRowCount = 0;
        EmitAnchorChangeIfDifferent(previousBitsSet);
        return;
    }
    mProxyRowCount = mProxyModel->rowCount();
    if (mBuckets.empty() || mProxyRowCount <= 0)
    {
        EmitAnchorChangeIfDifferent(previousBitsSet);
        return;
    }

    const std::vector<std::size_t> logRows = mProxyModel->LogRowsInDisplayOrder();
    // Without a level column the index is -1, which is no column of the table, so every row counts as Unknown.
    std::vector<loglib::LevelBucket> levels(mBuckets.size());
    loglib::CountLevelsByPosition(mSourceModel->Table(), static_cast<std::size_t>(mLevelColumnIndex), logRows, levels);
    for (std::size_t i = 0; i < mBuckets.size(); ++i)
    {
        mBuckets[i].levels = levels[i];
    }
    if (mAnchors != nullptr && !mAnchors->Empty())
    {
        MarkAnchors(logRows);
    }

    // Fold current match rows in as part of the same walk. When
    // the bucketed API owns match state (row list empty, durable
    // counts retained), re-apply those counts so anchor edits /
    // hide→show / same-H resize don't wipe find highlights.
    FoldMatchTicksIntoBuckets();
    if (mMatchProxyRows.empty())
    {
        ApplyStoredMatchBucketCounts();
    }

    EmitAnchorChangeIfDifferent(previousBitsSet);
}

void OverviewRailModel::MarkAnchors(std::span<const std::size_t> logRows)
{
    for (std::size_t proxyRow = 0; proxyRow < logRows.size(); ++proxyRow)
    {
        const std::optional<uint8_t> slot = mSourceModel->Anchors().ColorOf(static_cast<int>(logRows[proxyRow]));
        if (!slot.has_value())
        {
            continue;
        }
        const int bucket = BucketForProxyRow(static_cast<int>(proxyRow));
        if (bucket < 0)
        {
            continue;
        }
        auto &mask = mBuckets[static_cast<std::size_t>(bucket)].anchorSlots;
        if (!mask.test(*slot))
        {
            mask.set(*slot);
            ++mAnchorBucketBitsSet;
        }
    }
}

void OverviewRailModel::RefreshMatchTicks()
{
    mBucketedMatchCount = 0;
    for (auto &bucket : mBuckets)
    {
        bucket.matchCount = 0;
    }
    if (mBuckets.empty() || mProxyRowCount <= 0)
    {
        return;
    }
    FoldMatchTicksIntoBuckets();
}

void OverviewRailModel::ScheduleRebuild()
{
    // The rail is hidden, so a rebuild would do nothing and still repaint. SetBucketCount counts again when it is
    // shown.
    if (mBuckets.empty())
    {
        return;
    }
    if (mRebuildTimer != nullptr && !mRebuildTimer->isActive())
    {
        mRebuildTimer->start();
    }
}

void OverviewRailModel::OnRebuildTimeout()
{
    RebuildInternal();
    emit bucketsChanged();
}

void OverviewRailModel::FoldMatchTicksIntoBuckets()
{
    if (mBuckets.empty() || mProxyRowCount <= 0)
    {
        return;
    }
    const std::size_t nBuckets = mBuckets.size();
    for (const int proxyRow : mMatchProxyRows)
    {
        if (proxyRow < 0 || proxyRow >= mProxyRowCount)
        {
            continue;
        }
        const std::size_t bucketIdx =
            (static_cast<std::size_t>(proxyRow) * nBuckets) / static_cast<std::size_t>(mProxyRowCount);
        const std::size_t bounded = std::min(bucketIdx, nBuckets - 1);
        ++mBuckets[bounded].matchCount;
        ++mBucketedMatchCount;
    }
}

void OverviewRailModel::ApplyStoredMatchBucketCounts()
{
    if (mMatchBucketCounts.size() != mBuckets.size() || mBuckets.empty())
    {
        return;
    }
    mBucketedMatchCount = mMatchBucketTotal;
    for (std::size_t i = 0; i < mBuckets.size(); ++i)
    {
        mBuckets[i].matchCount = mMatchBucketCounts[i];
    }
}

int OverviewRailModel::BucketForProxyRow(int proxyRow) const noexcept
{
    if (mProxyRowCount <= 0 || mBuckets.empty() || proxyRow < 0 || proxyRow >= mProxyRowCount)
    {
        return -1;
    }
    const std::size_t bucketIdx =
        (static_cast<std::size_t>(proxyRow) * mBuckets.size()) / static_cast<std::size_t>(mProxyRowCount);
    return static_cast<int>(std::min(bucketIdx, mBuckets.size() - 1));
}

int OverviewRailModel::ComputeLevelColumnIndex() const noexcept
{
    if (mSourceModel == nullptr)
    {
        return -1;
    }
    const auto &columns = mSourceModel->Layout().Columns();
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].type == loglib::ColumnType::Level)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void OverviewRailModel::EmitAnchorChangeIfDifferent(std::size_t previousBitsSet)
{
    if (previousBitsSet != mAnchorBucketBitsSet)
    {
        emit anchorBucketsChanged();
    }
}
