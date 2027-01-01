/**
 * @brief The numbers behind the histogram dock.
 *
 * It counts the rows of a log by time and level. HistogramWidget draws them. The buckets themselves come from
 * loglib::TimeHistogram, and this class keeps them up to date while the log grows and announces changes.
 *
 * The time axis covers all rows of the log, and the bars count the rows that the filter shows. So the axis stays when
 * the filter changes, also when the filter is a time range that was dragged in the histogram itself.
 */
#pragma once

#include "models/anchor_manager.hpp"
#include "support/scoped_connections.hpp"

#include <loglib/config/anchor_entry.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/query/time_histogram.hpp>
#include <loglib/support/theme.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QObject>
#include <QPointer>

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

class QTimer;

namespace logapp
{

class LogFilterModel;
class LogModel;

/**
 * @brief Keeps a time histogram of a LogModel.
 *
 * New rows are counted at once, but bucketsChanged waits for a moment and then covers all of them, so that a fast
 * stream does not repaint all the time.
 */
class HistogramModel : public QObject
{
    Q_OBJECT

public:
    /** @brief Bit mask of anchor palette slots represented in one bucket. */
    using AnchorSlotMask = std::bitset<loglib::ANCHOR_PALETTE_SIZE>;

    /** @brief Follows a log and its anchors. It borrows both, and each may be null. */
    HistogramModel(LogModel *logModel, AnchorManager *anchors, QObject *parent = nullptr);

    /** @brief The buckets with all rows of the log, which are the time axis. Empty if there is no time column. */
    [[nodiscard]] const loglib::TimeHistogram &Index() const noexcept
    {
        return mIndex;
    }

    /**
     * @brief The counts of the bars, one for each bucket of Index.
     *
     * They are counted when they are asked for, so a hidden histogram costs nothing after a change of the filter. The
     * span is valid until the log or the filter changes.
     */
    [[nodiscard]] std::span<const loglib::LevelBucket> Bars() const;

    /** @brief Whether Bars leaves out the rows that the filter hides, which is so from the start. */
    [[nodiscard]] bool CountsOnlyShownRows() const noexcept
    {
        return mCountsOnlyShownRows;
    }
    void SetCountsOnlyShownRows(bool onlyShown);

    /** @brief How many rows the bars stand for. It includes the rows without a time, which are in no bar. */
    [[nodiscard]] int CountedRows() const;

    /** @brief How many of the counted rows have no time. */
    [[nodiscard]] int CountedRowsWithoutTime() const;

    /** @brief How many rows the log has. */
    [[nodiscard]] int LogRows() const;

    /** @brief What there is to draw: bars, or the reason why there are none. */
    enum class Content
    {
        Bars,
        NoLog,
        ReadingRows,
        NoRows,
        NoTimeColumn,
        NoShownRows,
        NoTimes,
    };
    [[nodiscard]] Content CurrentContent() const;

    /** @brief Sets the bucket size and keeps it until ResetBucketSizeToAuto. */
    void SetBucketSize(loglib::HistogramBucketSize size);

    /** @brief Chooses a bucket size for the time range, unless the user has set one. */
    void ApplyAutoBucketSize();

    /** @brief Clears the bucket-size pin and applies automatic sizing. */
    void ResetBucketSizeToAuto();

    /** @brief Rebuilds the bucket index from all current log rows. */
    void Rebuild();

    /**
     * @brief Follows another log, its filtered rows and its anchors instead. Each may be null.
     *
     * The bucket size is chosen automatically again. With deferRebuild the rows are not counted until PumpDeferredBind.
     * A hidden dock uses this, so switching tabs stays fast.
     */
    void BindSources(LogModel *logModel, LogFilterModel *filter, AnchorManager *anchors, bool deferRebuild = false);

    /** @brief Completes a pending deferred rebuild and auto-size pass. */
    void PumpDeferredBind();

    /** @brief Whether counting was put off and PumpDeferredBind has not run yet. */
    [[nodiscard]] bool IsDeferredBindPending() const noexcept
    {
        return mDeferredBindPending;
    }

    /** @brief Whether the user has set the bucket size. */
    [[nodiscard]] bool IsBucketSizePinned() const noexcept
    {
        return mBucketSizePinned;
    }

    /** @brief Drops a waiting bucketsChanged. */
    void CancelPendingEmit() noexcept;

    /** @brief The zone of the bound log model for showing times, or UTC when no model is bound. */
    [[nodiscard]] loglib::TimeZoneContext TimeZone() const;

    /** @brief The time column, or -1 if there is none. */
    [[nodiscard]] int TimeColumnIndex() const noexcept
    {
        return mTimeColumnIndex;
    }

    /** @brief Whether the log has a time column. */
    [[nodiscard]] bool HasTimeColumn() const noexcept
    {
        return mTimeColumnIndex >= 0;
    }

    /** @brief The first Level column, or -1 if there is none. */
    [[nodiscard]] int LevelColumnIndex() const noexcept
    {
        return mLevelColumnIndex;
    }

    /**
     * @brief The first row of the log that is in a bucket and that the filter shows, or -1 if there is none. The table
     * can go to this row.
     */
    [[nodiscard]] int FirstRowInBucket(std::size_t bucketIndex) const;

    /** @brief Minimum and maximum observed timestamps. */
    struct TimeRange
    {
        loglib::TimeStamp min;
        loglib::TimeStamp max;
    };
    /** @brief The first and last timestamp, or nullopt if no row has one. */
    [[nodiscard]] std::optional<TimeRange> ObservedRange() const;

    /** @brief The anchor colors in each bucket. Empty without an AnchorManager. */
    [[nodiscard]] std::span<const AnchorSlotMask> AnchorSlotsPerBucket() const noexcept
    {
        return {mAnchorSlotPerBucket.data(), mAnchorSlotPerBucket.size()};
    }

    /** @brief Whether any bucket contains an anchor. */
    [[nodiscard]] bool HasAnchorTicks() const noexcept
    {
        return mAnchorBucketBitsSet > 0;
    }

    /**
     * @brief The earliest anchored row from bucketBegin to before bucketEnd, or -1 if there is none. A row that the
     * filter shows goes before one that it hides.
     */
    [[nodiscard]] int FirstAnchoredRowInBucketRange(std::size_t bucketBegin, std::size_t bucketEnd) const;

signals:
    /** @brief Emitted by SetBucketSize and ResetBucketSizeToAuto, which carry out a choice of the user. */
    void bucketSizeChosen();

    /** @brief The buckets changed. It is held back for a moment, so many changes give one signal. */
    void bucketsChanged();

    /** @brief The log gained or lost its time column. */
    void timeColumnAvailabilityChanged(bool hasTimeColumn);

    void countsOnlyShownRowsChanged(bool onlyShown);

    /** @brief Emitted immediately when per-bucket anchor masks change. */
    void anchorBucketsChanged();

private:
    void OnRowsInserted(const QModelIndex &parent, int first, int last);
    void OnRowsRemoved(const QModelIndex &parent, int first, int last);
    void OnModelReset();

    /** @brief Forgets the counts of the shown rows after the filter changed or rows were dropped. */
    void OnShownRowsChanged();

    /** @brief Notes new rows of the filtered model, so that only they have to be counted. */
    void OnShownRowsInserted(const QModelIndex &parent, int first, int last);

    /** @brief Whether the filter hides any row. */
    [[nodiscard]] bool HidesRows() const;

    /** @brief Whether Bars differs from the buckets of Index. */
    [[nodiscard]] bool LeavesOutRows() const
    {
        return mCountsOnlyShownRows && HidesRows();
    }

    /** @brief Whether the filter shows a row of the log. */
    [[nodiscard]] bool IsShown(int row) const;

    /** @brief Brings mShown up to date. */
    void CountShownRows() const;

    /** @brief Refreshes cached enum-column indices and rebuilds when needed. */
    void OnEnumColumnsChanged();

    /** @brief Refreshes cached indices after source columns move. */
    void OnColumnsMoved();

    /** @brief Updates the anchor colors after one anchor changed. */
    void OnAnchorChanged(const AnchorManager::Key &key);

    /** @brief Rebuilds anchor masks after a bulk anchor change. */
    void OnAnchorsReset();

    /** @brief Counts the rows from first to last, both inclusive. */
    void AppendRange(int first, int last);

    [[nodiscard]] int ComputeTimeColumnIndex() const;

    /** @brief The level column that the log has now, or -1. */
    [[nodiscard]] int LevelColumnOfLog() const;

    /** @brief The timestamp of a row, or nullopt if it has none. */
    [[nodiscard]] std::optional<loglib::TimeStamp> TimeStampForRow(int row) const;

    /** @brief The level of a row, or Unknown if it has none. */
    [[nodiscard]] loglib::LogLevel LevelForRow(int row) const;

    /** @brief Starts the coalesced bucket-change timer if idle. */
    void ScheduleEmit();

    /** @brief Invalidates the lazy first-row-per-bucket cache. */
    void InvalidateFirstRowCache() const noexcept;

    /** @brief Finds the first row of each bucket, or -1 for an empty one. */
    [[nodiscard]] std::vector<int> BuildFirstRowCache() const;

    /** @brief Rebuilds all per-bucket anchor masks. */
    void RebuildAnchorBuckets();

    /**
     * @brief Adds the color of one anchor to its bucket.
     *
     * @return The bucket, or nullopt if the row is not loaded or has no timestamp.
     */
    [[nodiscard]] std::optional<std::size_t> UpdateAnchorSlotForKey(const AnchorManager::Key &key);

    /** @brief Resizes anchor masks to match the current bucket vector. */
    void SyncAnchorBucketVectorSize();

    QPointer<LogModel> mLogModel;
    QPointer<LogFilterModel> mFilter;
    QPointer<AnchorManager> mAnchors;
    loglib::TimeHistogram mIndex;

    /** @brief The counts of the rows that a filter shows. They are only used while it hides some. */
    struct ShownRows
    {
        std::vector<loglib::LevelBucket> buckets;

        /** @brief The sum of the buckets. */
        std::uint64_t total = 0;

        /** @brief The axis that the rows were counted on. */
        loglib::TimeStamp origin;
        loglib::HistogramBucketSize bucketSize = loglib::HistogramBucketSize::OneSecond;

        /** @brief Rows of the log that are not counted yet. */
        std::vector<std::size_t> newRows;

        /** @brief Whether all rows have to be counted again. */
        bool isStale = true;
    };
    mutable ShownRows mShown;

    int mTimeColumnIndex = -1;
    int mLevelColumnIndex = -1;
    QTimer *mEmitTimer = nullptr;

    bool mCountsOnlyShownRows = true;

    // Suppresses automatic bucket-size selection after a user choice.
    bool mBucketSizePinned = false;

    // True while a deferred source rebuild remains outstanding.
    bool mDeferredBindPending = false;

    /** @brief The first row of each bucket, or nullopt if it has to be worked out again. */
    mutable std::optional<std::vector<int>> mFirstRowPerBucketCache;

    /** @brief The anchor colors in each bucket. */
    std::vector<AnchorSlotMask> mAnchorSlotPerBucket;

    /** @brief The number of colors in mAnchorSlotPerBucket, which makes HasAnchorTicks quick. */
    std::size_t mAnchorBucketBitsSet = 0;

    // Subscriptions owned by the current source binding.
    ScopedConnections mSourceConnections;

    /** @brief Installs subscriptions for the current source aliases. */
    void InstallSourceSubscriptions();
};

} // namespace logapp
