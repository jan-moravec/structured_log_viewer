#include "models/histogram_model.hpp"

#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/query/level_counts.hpp>
#include <loglib/query/time_histogram.hpp>
#include <loglib/table/log_table.hpp>

#include <QAbstractItemModel>
#include <QAbstractProxyModel>
#include <QModelIndex>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace
{

/**
 * The wait before bucketsChanged in milliseconds. A live tail delivers its batches at about this pace, so each one
 * causes at most one repaint.
 */
constexpr int EMIT_COALESCE_MS = 50;

/** With more new rows than this, counting all rows again is simpler than keeping a list of them. */
constexpr std::size_t MAX_NEW_ROWS = 65'536;

} // namespace

HistogramModel::HistogramModel(LogModel *logModel, AnchorManager *anchors, QObject *parent)
    : QObject(parent), mLogModel(logModel), mAnchors(anchors)
{
    mEmitTimer = new QTimer(this);
    mEmitTimer->setSingleShot(true);
    mEmitTimer->setInterval(EMIT_COALESCE_MS);
    // The timer belongs to this model and not to its source, so keep the connection out of mSourceConnections.
    connect(mEmitTimer, &QTimer::timeout, this, &HistogramModel::bucketsChanged);

    InstallSourceSubscriptions();

    // Prime with any rows already in the model (dock created after load).
    OnModelReset();
}

void HistogramModel::InstallSourceSubscriptions()
{
    if (mLogModel != nullptr)
    {
        mSourceConnections +=
            connect(mLogModel, &QAbstractItemModel::rowsInserted, this, &HistogramModel::OnRowsInserted);
        mSourceConnections +=
            connect(mLogModel, &QAbstractItemModel::rowsRemoved, this, &HistogramModel::OnRowsRemoved);
        mSourceConnections += connect(mLogModel, &QAbstractItemModel::modelReset, this, &HistogramModel::OnModelReset);
        // A log can end without a single row, and then nothing else tells that no more rows come.
        mSourceConnections += connect(mLogModel, &LogModel::streamingFinished, this, &HistogramModel::ScheduleEmit);
        // A batch can move the time or the level column to its usual place, and rowsInserted does not tell.
        mSourceConnections += connect(
            mLogModel,
            &QAbstractItemModel::columnsMoved,
            this,
            [this](const QModelIndex &, int, int, const QModelIndex &, int) { OnColumnsMoved(); }
        );
        // A column can become the level column or stop being it. OnEnumColumnsChanged compares.
        mSourceConnections +=
            connect(mLogModel, &LogModel::enumColumnsChanged, this, [this](EnumColumnsChangeReason, int) {
                OnEnumColumnsChanged();
            });
    }

    if (mFilter != nullptr)
    {
        // LogFilterModel announces a new filter as a changed layout.
        mSourceConnections +=
            connect(mFilter, &QAbstractItemModel::layoutChanged, this, &HistogramModel::OnShownRowsChanged);
        mSourceConnections +=
            connect(mFilter, &QAbstractItemModel::modelReset, this, &HistogramModel::OnShownRowsChanged);
        mSourceConnections +=
            connect(mFilter, &QAbstractItemModel::rowsRemoved, this, &HistogramModel::OnShownRowsChanged);
        mSourceConnections +=
            connect(mFilter, &QAbstractItemModel::rowsInserted, this, &HistogramModel::OnShownRowsInserted);
    }

    if (mAnchors != nullptr)
    {
        mSourceConnections += connect(mAnchors, &AnchorManager::anchorChanged, this, &HistogramModel::OnAnchorChanged);
        mSourceConnections += connect(mAnchors, &AnchorManager::anchorsReset, this, &HistogramModel::OnAnchorsReset);
    }
}

void HistogramModel::BindSources(LogModel *logModel, LogFilterModel *filter, AnchorManager *anchors, bool deferRebuild)
{
    // Cancel notification and disconnect before replacing borrowed
    // sources. Their bucket and anchor projections cannot be reused.

    CancelPendingEmit();
    mSourceConnections.Clear();

    mLogModel = logModel;
    mFilter = filter;
    mAnchors = anchors;

    // Drop masks before exposing the new source geometry.
    mAnchorSlotPerBucket.clear();
    mAnchorBucketBitsSet = 0;

    InstallSourceSubscriptions();

    // Reset the pin latch so the new sources receive a fresh auto-pick.
    // Callers reapply any saved explicit pin after this swap.
    mBucketSizePinned = false;

    // Always update the columns and announce the time column. The dock needs to know them even if it does not show the
    // buckets yet.
    const int newTimeColumn = ComputeTimeColumnIndex();
    const bool availabilityChanged = (newTimeColumn >= 0) != (mTimeColumnIndex >= 0);
    mTimeColumnIndex = newTimeColumn;
    mLevelColumnIndex = ComputeLevelColumnIndex();
    if (availabilityChanged)
    {
        emit timeColumnAvailabilityChanged(mTimeColumnIndex >= 0);
    }

    if (deferRebuild)
    {
        // Incremental appends remain subscribed while the full walk is deferred.
        mDeferredBindPending = true;
        return;
    }

    mDeferredBindPending = false;
    Rebuild();
    ApplyAutoBucketSize();
}

void HistogramModel::PumpDeferredBind()
{
    if (!mDeferredBindPending)
    {
        return;
    }
    mDeferredBindPending = false;
    Rebuild();
    ApplyAutoBucketSize();
}

void HistogramModel::CancelPendingEmit() noexcept
{
    if (mEmitTimer != nullptr && mEmitTimer->isActive())
    {
        mEmitTimer->stop();
    }
}

void HistogramModel::SetBucketSize(loglib::HistogramBucketSize size)
{
    mBucketSizePinned = true;
    if (mIndex.BucketSize() != size)
    {
        mIndex.SetBucketSize(size); // Also resets internal buckets.
        Rebuild();
    }
    emit bucketSizeChosen();
}

void HistogramModel::ApplyAutoBucketSize()
{
    if (mBucketSizePinned)
    {
        return;
    }
    const auto range = ObservedRange();
    if (!range.has_value())
    {
        return;
    }
    const auto picked = loglib::TimeHistogram::AutoBucketSize(range->min, range->max);
    if (picked == mIndex.BucketSize())
    {
        return;
    }
    mIndex.SetBucketSize(picked);
    Rebuild();
}

void HistogramModel::ResetBucketSizeToAuto()
{
    // Drop the pin so the auto-pick below isn't vetoed.
    mBucketSizePinned = false;
    ApplyAutoBucketSize();
    emit bucketSizeChosen();
}

std::span<const loglib::LevelBucket> HistogramModel::Bars() const
{
    if (!LeavesOutRows() || mIndex.Empty())
    {
        return mIndex.Buckets();
    }
    CountShownRows();
    return mShown.buckets;
}

void HistogramModel::CountShownRows() const
{
    const std::size_t bucketCount = mIndex.Buckets().size();
    // A row with an earlier time moves the start of the axis, and a very late one makes the buckets wider.
    const bool sameAxis = mShown.origin == mIndex.Origin() && mShown.bucketSize == mIndex.BucketSize() &&
                          mShown.buckets.size() <= bucketCount;
    std::vector<std::size_t> rows;
    if (mShown.isStale || !sameAxis)
    {
        mShown.buckets.assign(bucketCount, {});
        mShown.origin = mIndex.Origin();
        mShown.bucketSize = mIndex.BucketSize();
        mShown.isStale = false;
        rows = mFilter->LogRowsInDisplayOrder();
    }
    else
    {
        mShown.buckets.resize(bucketCount);
        rows.swap(mShown.newRows);
    }
    mShown.newRows.clear();
    loglib::AddLevelCountsByTime(
        mLogModel->Table(),
        static_cast<std::size_t>(mTimeColumnIndex),
        static_cast<std::size_t>(mLevelColumnIndex),
        rows,
        mIndex,
        mShown.buckets
    );
    mShown.total = 0;
    for (const loglib::LevelBucket &bucket : mShown.buckets)
    {
        mShown.total += bucket.Total();
    }
}

void HistogramModel::SetCountsOnlyShownRows(bool onlyShown)
{
    if (onlyShown == mCountsOnlyShownRows)
    {
        return;
    }
    mCountsOnlyShownRows = onlyShown;
    emit countsOnlyShownRowsChanged(onlyShown);
    ScheduleEmit();
}

int HistogramModel::LogRows() const
{
    return mLogModel != nullptr ? mLogModel->rowCount() : 0;
}

int HistogramModel::CountedRows() const
{
    return LeavesOutRows() ? mFilter->rowCount() : LogRows();
}

int HistogramModel::CountedRowsWithoutTime() const
{
    if (Bars().empty())
    {
        return CountedRows();
    }
    return CountedRows() - static_cast<int>(LeavesOutRows() ? mShown.total : mIndex.TotalRowCount());
}

HistogramModel::Content HistogramModel::CurrentContent() const
{
    if (LogRows() == 0)
    {
        if (mLogModel == nullptr || mLogModel->Data().Sources().empty())
        {
            return Content::NoLog;
        }
        return mLogModel->IsStreamingActive() ? Content::ReadingRows : Content::NoRows;
    }
    if (!HasTimeColumn())
    {
        return Content::NoTimeColumn;
    }
    if (CountedRows() == 0)
    {
        return Content::NoShownRows;
    }
    return CountedRowsWithoutTime() < CountedRows() ? Content::Bars : Content::NoTimes;
}

bool HistogramModel::HidesRows() const
{
    return mFilter != nullptr && mLogModel != nullptr && mFilter->rowCount() != mLogModel->rowCount();
}

bool HistogramModel::IsShown(int row) const
{
    if (!HidesRows())
    {
        return true;
    }
    // The model of the row order is between the log and the filter.
    const auto *const order = qobject_cast<const QAbstractProxyModel *>(mFilter->sourceModel());
    const QModelIndex logIndex = mLogModel->index(row, 0);
    return mFilter->mapFromSource(order != nullptr ? order->mapFromSource(logIndex) : logIndex).isValid();
}

void HistogramModel::OnShownRowsChanged()
{
    mShown.isStale = true;
    mShown.newRows.clear();
    InvalidateFirstRowCache();
    ScheduleEmit();
}

void HistogramModel::OnShownRowsInserted(const QModelIndex &parent, int first, int last)
{
    (void)parent;
    const auto count = static_cast<std::size_t>(last - first) + 1;
    // While every row is shown, the counts of the axis are used and these here are not kept up to date.
    if (mShown.isStale || !HidesRows() || mShown.newRows.size() + count > MAX_NEW_ROWS)
    {
        OnShownRowsChanged();
        return;
    }
    for (int row = first; row <= last; ++row)
    {
        QModelIndex index = mFilter->index(row, 0);
        while (const auto *const proxy = qobject_cast<const QAbstractProxyModel *>(index.model()))
        {
            index = proxy->mapToSource(index);
        }
        mShown.newRows.push_back(static_cast<std::size_t>(index.row()));
    }
    InvalidateFirstRowCache();
    ScheduleEmit();
}

void HistogramModel::Rebuild()
{
    mShown.isStale = true;
    InvalidateFirstRowCache();
    if (mLogModel == nullptr)
    {
        mIndex.Reset();
        SyncAnchorBucketVectorSize();
        RebuildAnchorBuckets();
        ScheduleEmit();
        return;
    }
    mIndex.Reset();
    if (mTimeColumnIndex < 0)
    {
        SyncAnchorBucketVectorSize();
        RebuildAnchorBuckets();
        ScheduleEmit();
        return;
    }
    const int rowCount = mLogModel->rowCount();
    if (rowCount > 0)
    {
        AppendRange(0, rowCount - 1);
    }
    // AppendRange only added the anchors of the new rows. The buckets are new, so assign all anchors again.
    RebuildAnchorBuckets();
    ScheduleEmit();
}

int HistogramModel::FirstAnchoredRowInBucketRange(std::size_t bucketBegin, std::size_t bucketEnd) const
{
    if (mAnchors == nullptr || mLogModel == nullptr || mTimeColumnIndex < 0 || bucketBegin >= bucketEnd)
    {
        return -1;
    }
    // The anchor set is small (single digits to tens); an O(anchors) scan
    // is cheaper than maintaining a separate bucket->anchor row index.
    // Runtime-only anchors are included so in-memory streams still route.
    int bestRow = -1;
    bool bestIsShown = false;
    for (const auto &entry : mAnchors->EntriesIncludingRuntimeOnly())
    {
        const AnchorManager::Key key{.locator = entry.pathKey, .lineId = entry.lineId};
        const int row = mLogModel->Anchors().RowOf(key);
        if (row < 0)
        {
            continue;
        }
        const auto ts = TimeStampForRow(row);
        if (!ts.has_value())
        {
            continue;
        }
        const auto bucketOpt = mIndex.BucketOf(*ts);
        if (!bucketOpt.has_value())
        {
            continue;
        }
        const std::size_t bucket = *bucketOpt;
        if (bucket < bucketBegin || bucket >= bucketEnd)
        {
            continue;
        }
        const bool isShown = IsShown(row);
        if (bestRow < 0 || (isShown && !bestIsShown) || (isShown == bestIsShown && row < bestRow))
        {
            bestRow = row;
            bestIsShown = isShown;
        }
    }
    return bestRow;
}

int HistogramModel::FirstRowInBucket(std::size_t bucketIndex) const
{
    if (mLogModel == nullptr || mTimeColumnIndex < 0)
    {
        return -1;
    }
    if (bucketIndex >= mIndex.Buckets().size())
    {
        return -1;
    }
    // Lazy build. First click after a data change is O(N); later
    // clicks are O(1). The cache is invalidated on every mutation.
    if (!mFirstRowPerBucketCache.has_value())
    {
        // Assign the result here instead of in the function, so that clang-tidy can see that the optional has a value.
        mFirstRowPerBucketCache = BuildFirstRowCache();
    }
    const auto &cache = *mFirstRowPerBucketCache;
    if (bucketIndex >= cache.size())
    {
        return -1;
    }
    return cache[bucketIndex];
}

std::optional<HistogramModel::TimeRange> HistogramModel::ObservedRange() const
{
    if (mLogModel == nullptr || mTimeColumnIndex < 0)
    {
        return std::nullopt;
    }
    // The index knows the exact first and last timestamp. The ends of the buckets would make the range too long and
    // mislead the choice of a bucket size.
    const auto minTs = mIndex.MinTimestamp();
    const auto maxTs = mIndex.MaxTimestamp();
    if (minTs.has_value() && maxTs.has_value())
    {
        return TimeRange{.min = *minTs, .max = *maxTs};
    }
    // Slow path: the index is empty but the model has rows. Happens
    // when every row's timestamp failed to parse. Walk the model
    // rather than lie about the range.
    const int rowCount = mLogModel->rowCount();
    if (rowCount == 0)
    {
        return std::nullopt;
    }
    std::optional<loglib::TimeStamp> walkedMin;
    std::optional<loglib::TimeStamp> walkedMax;
    for (int row = 0; row < rowCount; ++row)
    {
        const auto ts = TimeStampForRow(row);
        if (!ts.has_value())
        {
            continue;
        }
        if (!walkedMin.has_value() || *ts < *walkedMin)
        {
            walkedMin = ts;
        }
        if (!walkedMax.has_value() || *ts > *walkedMax)
        {
            walkedMax = ts;
        }
    }
    if (!walkedMin.has_value() || !walkedMax.has_value())
    {
        return std::nullopt;
    }
    return TimeRange{.min = *walkedMin, .max = *walkedMax};
}

void HistogramModel::OnRowsInserted(const QModelIndex &parent, int first, int last)
{
    (void)parent; // Table model: parent is always root.

    // A parser can find the type of a column late and then converts the rows before it. Count all rows again in that
    // case. Check both columns here, so that a batch that changes both causes one pass.
    const int freshTimeColumn = ComputeTimeColumnIndex();
    const int freshLevelColumn = ComputeLevelColumnIndex();
    if (freshTimeColumn != mTimeColumnIndex || freshLevelColumn != mLevelColumnIndex)
    {
        const bool wasUnavailable = mTimeColumnIndex < 0;
        mTimeColumnIndex = freshTimeColumn;
        mLevelColumnIndex = freshLevelColumn;
        if (wasUnavailable != (mTimeColumnIndex < 0))
        {
            emit timeColumnAvailabilityChanged(mTimeColumnIndex >= 0);
        }
        Rebuild();
        ApplyAutoBucketSize();
        return;
    }

    if (mTimeColumnIndex < 0)
    {
        // There are no bars, but the reason for that can be another one now.
        ScheduleEmit();
        return;
    }
    AppendRange(first, last);
    ScheduleEmit();
}

void HistogramModel::OnRowsRemoved(const QModelIndex &parent, int first, int last)
{
    (void)parent;
    (void)first;
    (void)last;
    // Retention eviction: we can't cheaply subtract removed rows
    // (their (ts, level) are gone by the time this fires). Rebuild
    // is O(N); the 1M-row benchmark clocks ~3.5 ms so it's affordable.
    Rebuild();
}

void HistogramModel::OnModelReset()
{
    const int newTimeColumn = ComputeTimeColumnIndex();
    const bool availabilityChanged = (newTimeColumn >= 0) != (mTimeColumnIndex >= 0);
    mTimeColumnIndex = newTimeColumn;
    mLevelColumnIndex = ComputeLevelColumnIndex();
    if (availabilityChanged)
    {
        emit timeColumnAvailabilityChanged(mTimeColumnIndex >= 0);
    }
    // Drop the pin so a fresh session gets a fresh auto rung.
    mBucketSizePinned = false;
    Rebuild();
    ApplyAutoBucketSize();
}

void HistogramModel::OnEnumColumnsChanged()
{
    // Do nothing if neither column moved. A dictionary grows in many batches of a wide log, and counting everything
    // again each time would be slow. The level of a row is not cached, so new spellings need no pass either.
    const int freshTimeColumn = ComputeTimeColumnIndex();
    const int freshLevelColumn = ComputeLevelColumnIndex();
    if (freshTimeColumn == mTimeColumnIndex && freshLevelColumn == mLevelColumnIndex)
    {
        return;
    }
    const bool wasUnavailable = mTimeColumnIndex < 0;
    mTimeColumnIndex = freshTimeColumn;
    mLevelColumnIndex = freshLevelColumn;
    if (wasUnavailable != (mTimeColumnIndex < 0))
    {
        emit timeColumnAvailabilityChanged(mTimeColumnIndex >= 0);
    }
    // Rows from before were counted as Unknown.
    Rebuild();
}

void HistogramModel::OnColumnsMoved()
{
    // Bail if neither tracked column moved -- e.g. the user dragged
    // an unrelated header, which mustn't repaint the strip.
    const int freshTimeColumn = ComputeTimeColumnIndex();
    const int freshLevelColumn = ComputeLevelColumnIndex();
    if (freshTimeColumn == mTimeColumnIndex && freshLevelColumn == mLevelColumnIndex)
    {
        return;
    }
    const bool wasUnavailable = mTimeColumnIndex < 0;
    mTimeColumnIndex = freshTimeColumn;
    mLevelColumnIndex = freshLevelColumn;
    if (wasUnavailable != (mTimeColumnIndex < 0))
    {
        emit timeColumnAvailabilityChanged(mTimeColumnIndex >= 0);
    }
    // The move changed column identity behind existing rows, so
    // rebuild against the fresh identity.
    Rebuild();
    ApplyAutoBucketSize();
}

void HistogramModel::AppendRange(int first, int last)
{
    if (mLogModel == nullptr || mTimeColumnIndex < 0)
    {
        return;
    }
    const int rowCount = mLogModel->rowCount();
    const int clampedLast = std::min(last, rowCount - 1);
    const bool trackAnchors = mAnchors != nullptr && !mAnchors->Empty();
    bool anchorMaskChanged = false;
    for (int row = std::max(0, first); row <= clampedLast; ++row)
    {
        const auto ts = TimeStampForRow(row);
        if (!ts.has_value())
        {
            continue;
        }
        mIndex.AddRow(*ts, LevelForRow(row));
        // Incremental anchor tick update: OR any anchored row's
        // palette slot into its bucket mask. Anchored rows are rare,
        // so the extra hashmap lookup is dwarfed by parse throughput.
        if (trackAnchors)
        {
            const auto slot = mLogModel->Anchors().ColorOf(row);
            if (slot.has_value())
            {
                const auto bucketOpt = mIndex.BucketOf(*ts);
                if (bucketOpt.has_value())
                {
                    // The new row may have added buckets.
                    SyncAnchorBucketVectorSize();
                    auto &mask = mAnchorSlotPerBucket[*bucketOpt];
                    if (!mask.test(*slot))
                    {
                        mask.set(*slot);
                        ++mAnchorBucketBitsSet;
                        anchorMaskChanged = true;
                    }
                }
            }
        }
    }
    // Do this without anchors in the batch too, so that OnAnchorChanged finds a place for every bucket.
    SyncAnchorBucketVectorSize();
    // The new rows may have moved the buckets.
    InvalidateFirstRowCache();
    if (anchorMaskChanged)
    {
        emit anchorBucketsChanged();
    }
}

loglib::TimeZoneContext HistogramModel::TimeZone() const
{
    return mLogModel != nullptr ? mLogModel->TimeZone() : loglib::TimeZoneContext{};
}

int HistogramModel::ComputeTimeColumnIndex() const
{
    if (mLogModel == nullptr)
    {
        return -1;
    }
    const auto &columns = mLogModel->Layout().Columns();
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].type == loglib::ColumnType::Time)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int HistogramModel::ComputeLevelColumnIndex() const
{
    if (mLogModel == nullptr)
    {
        return -1;
    }
    const auto &columns = mLogModel->Layout().Columns();
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].type == loglib::ColumnType::Level)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::optional<loglib::TimeStamp> HistogramModel::TimeStampForRow(int row) const
{
    if (mLogModel == nullptr || mTimeColumnIndex < 0)
    {
        return std::nullopt;
    }
    const auto value =
        mLogModel->Table().ValueAt(static_cast<std::size_t>(row), static_cast<std::size_t>(mTimeColumnIndex));
    const auto epochMicros = loglib::AsEpochMicroseconds(value);
    if (!epochMicros.has_value())
    {
        return std::nullopt;
    }
    return loglib::TimeStamp{std::chrono::microseconds{*epochMicros}};
}

loglib::LogLevel HistogramModel::LevelForRow(int row) const
{
    if (mLogModel == nullptr || mLevelColumnIndex < 0)
    {
        return loglib::LogLevel::Unknown;
    }
    // Use the column known here. The model repairs its own cached column while it appends, and this runs in the middle
    // of that. An unknown level counts as Unknown.
    const auto level =
        mLogModel->Table().LevelAt(static_cast<std::size_t>(row), static_cast<std::size_t>(mLevelColumnIndex));
    return level.value_or(loglib::LogLevel::Unknown);
}

void HistogramModel::ScheduleEmit()
{
    if (!mEmitTimer->isActive())
    {
        mEmitTimer->start();
    }
}

void HistogramModel::InvalidateFirstRowCache() const noexcept
{
    mFirstRowPerBucketCache.reset();
}

std::vector<int> HistogramModel::BuildFirstRowCache() const
{
    Q_ASSERT(mLogModel != nullptr);
    Q_ASSERT(mTimeColumnIndex >= 0);
    std::vector<int> cache(mIndex.Buckets().size(), -1);
    const bool hidesRows = HidesRows();
    const std::vector<std::size_t> shown = hidesRows ? mFilter->LogRowsInDisplayOrder() : std::vector<std::size_t>();
    const int count = hidesRows ? mFilter->rowCount() : mLogModel->rowCount();
    for (int i = 0; i < count; ++i)
    {
        const int row = hidesRows ? static_cast<int>(shown[static_cast<std::size_t>(i)]) : i;
        const auto ts = TimeStampForRow(row);
        if (!ts.has_value())
        {
            continue;
        }
        const auto bucketOpt = mIndex.BucketOf(*ts);
        if (!bucketOpt.has_value())
        {
            // Row outside the current index (shouldn't happen in
            // practice). Leave the slot at -1 -> "no visible row".
            continue;
        }
        const std::size_t bucketIdx = *bucketOpt;
        // The table can be sorted, so an earlier row can come later.
        if (bucketIdx < cache.size() && (cache[bucketIdx] == -1 || row < cache[bucketIdx]))
        {
            cache[bucketIdx] = row;
        }
    }
    return cache;
}

void HistogramModel::SyncAnchorBucketVectorSize()
{
    if (mAnchors == nullptr)
    {
        mAnchorSlotPerBucket.clear();
        mAnchorBucketBitsSet = 0;
        return;
    }
    const std::size_t bucketCount = mIndex.Buckets().size();
    if (mAnchorSlotPerBucket.size() == bucketCount)
    {
        return;
    }
    if (mAnchorSlotPerBucket.size() > bucketCount)
    {
        // Shrink: subtract the bits we're dropping.
        for (std::size_t i = bucketCount; i < mAnchorSlotPerBucket.size(); ++i)
        {
            mAnchorBucketBitsSet -= mAnchorSlotPerBucket[i].count();
        }
        mAnchorSlotPerBucket.resize(bucketCount);
        return;
    }
    // Grow: new entries are zero-masks, so the popcount is unchanged.
    mAnchorSlotPerBucket.resize(bucketCount);
}

void HistogramModel::RebuildAnchorBuckets()
{
    // Assign all anchors again, and emit anchorBucketsChanged only if the result differs.
    if (mAnchors == nullptr)
    {
        if (mAnchorBucketBitsSet > 0 || !mAnchorSlotPerBucket.empty())
        {
            mAnchorSlotPerBucket.clear();
            mAnchorBucketBitsSet = 0;
            emit anchorBucketsChanged();
        }
        return;
    }
    // Snapshot so we detect a real change rather than emitting on
    // every reset. Bitset comparison stays cheap at ~500 buckets.
    std::vector<AnchorSlotMask> previous;
    previous.swap(mAnchorSlotPerBucket);
    const std::size_t previousBitsSet = mAnchorBucketBitsSet;
    mAnchorBucketBitsSet = 0;

    SyncAnchorBucketVectorSize();

    if (mLogModel == nullptr || mTimeColumnIndex < 0)
    {
        if (previousBitsSet > 0)
        {
            emit anchorBucketsChanged();
        }
        return;
    }

    for (const auto &entry : mAnchors->EntriesIncludingRuntimeOnly())
    {
        const AnchorManager::Key key{.locator = entry.pathKey, .lineId = entry.lineId};
        (void)UpdateAnchorSlotForKey(key);
    }

    const bool changed =
        previousBitsSet != mAnchorBucketBitsSet || previous.size() != mAnchorSlotPerBucket.size() ||
        !std::equal(previous.begin(), previous.end(), mAnchorSlotPerBucket.begin(), mAnchorSlotPerBucket.end());
    if (changed)
    {
        emit anchorBucketsChanged();
    }
}

std::optional<std::size_t> HistogramModel::UpdateAnchorSlotForKey(const AnchorManager::Key &key)
{
    if (mAnchors == nullptr || mLogModel == nullptr || mTimeColumnIndex < 0)
    {
        return std::nullopt;
    }
    const int row = mLogModel->Anchors().RowOf(key);
    if (row < 0)
    {
        return std::nullopt;
    }
    const auto slot = mAnchors->ColorFor(key);
    if (!slot.has_value())
    {
        return std::nullopt;
    }
    const auto ts = TimeStampForRow(row);
    if (!ts.has_value())
    {
        return std::nullopt;
    }
    const auto bucketOpt = mIndex.BucketOf(*ts);
    if (!bucketOpt.has_value())
    {
        return std::nullopt;
    }
    const std::size_t bucketIdx = *bucketOpt;
    if (bucketIdx >= mAnchorSlotPerBucket.size())
    {
        return std::nullopt;
    }
    auto &mask = mAnchorSlotPerBucket[bucketIdx];
    if (!mask.test(*slot))
    {
        mask.set(*slot);
        ++mAnchorBucketBitsSet;
    }
    return bucketIdx;
}

void HistogramModel::OnAnchorChanged(const AnchorManager::Key &key)
{
    if (mAnchors == nullptr)
    {
        return;
    }
    // Diffing per-slot is fragile (a recolor drops the old slot from
    // AnchorManager before this fires). Instead, rebuild the affected
    // bucket from scratch by walking every anchor whose row lands in
    // it -- cheap given typical anchor counts.
    SyncAnchorBucketVectorSize();

    // Resolve the changed key to its bucket. Falls back to a full
    // rebuild when the key can't be localized (rare: remove after
    // retention eviction).
    std::optional<std::size_t> targetBucket;
    if (mLogModel != nullptr && mTimeColumnIndex >= 0)
    {
        const int row = mLogModel->Anchors().RowOf(key);
        if (row >= 0)
        {
            const auto ts = TimeStampForRow(row);
            if (ts.has_value())
            {
                targetBucket = mIndex.BucketOf(*ts);
            }
        }
    }

    if (!targetBucket.has_value())
    {
        RebuildAnchorBuckets();
        return;
    }

    // Rebuild just that bucket: clear, then reseed from every anchor
    // whose row lands in it.
    const std::size_t bucketIdx = *targetBucket;
    if (bucketIdx >= mAnchorSlotPerBucket.size())
    {
        return;
    }
    AnchorSlotMask &mask = mAnchorSlotPerBucket[bucketIdx];
    const AnchorSlotMask previous = mask;
    mAnchorBucketBitsSet -= mask.count();
    mask.reset();

    for (const auto &entry : mAnchors->EntriesIncludingRuntimeOnly())
    {
        const AnchorManager::Key entryKey{.locator = entry.pathKey, .lineId = entry.lineId};
        const int row = mLogModel->Anchors().RowOf(entryKey);
        if (row < 0)
        {
            continue;
        }
        const auto ts = TimeStampForRow(row);
        if (!ts.has_value())
        {
            continue;
        }
        const auto anchorBucket = mIndex.BucketOf(*ts);
        if (!anchorBucket.has_value() || *anchorBucket != bucketIdx)
        {
            continue;
        }
        if (!mask.test(entry.colorIndex))
        {
            mask.set(entry.colorIndex);
        }
    }
    mAnchorBucketBitsSet += mask.count();
    if (mask != previous)
    {
        emit anchorBucketsChanged();
    }
}

void HistogramModel::OnAnchorsReset()
{
    RebuildAnchorBuckets();
}
