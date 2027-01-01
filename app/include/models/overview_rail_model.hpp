/**
 * @brief The numbers behind the overview rail next to the scroll bar.
 *
 * The rail is a small picture of the whole table, with the levels, the find matches and the anchors. OverviewRailWidget
 * draws what this class counts.
 */
#pragma once

#include "models/anchor_manager.hpp"

#include <loglib/config/anchor_entry.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/query/time_histogram.hpp>
#include <loglib/support/theme.hpp>

#include <QModelIndex>
#include <QObject>
#include <QPointer>

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

class QTimer;

namespace logapp
{

class LogFilterModel;
class LogModel;

/**
 * @brief Counts the shown rows in one bucket for each pixel of the rail.
 *
 * It counts the rows of the last proxy, after filtering and in display order. A place on the rail therefore matches the
 * same place on the scroll bar, also when the newest row comes first.
 */
class OverviewRailModel : public QObject
{
    Q_OBJECT

public:
    /** @brief What one pixel of the rail shows. */
    struct Bucket
    {
        // NOLINTBEGIN(misc-non-private-member-variables-in-classes)
        /** @brief The number of rows of each level. Rows without a known level count as Unknown. */
        loglib::LevelBucket levels{};

        /** @brief The number of find matches. */
        uint32_t matchCount = 0;

        /** @brief The colors of the anchors in the bucket, one bit for each palette slot. */
        std::bitset<loglib::ANCHOR_PALETTE_SIZE> anchorSlots;
        // NOLINTEND(misc-non-private-member-variables-in-classes)
    };

    /**
     * @brief Creates a rail over the rows that proxyModel shows.
     *
     * The rail borrows all three objects. Each may be null, which gives a rail without rows or without anchor ticks.
     * The sourceModel is the LogModel at the bottom of proxyModel.
     */
    OverviewRailModel(
        LogFilterModel *proxyModel, LogModel *sourceModel, AnchorManager *anchors, QObject *parent = nullptr
    );

    /**
     * @brief Sets the height of the rail in pixels and counts again at once.
     *
     * Zero is for a hidden rail. It then ignores every change, which costs nothing.
     */
    void SetBucketCount(std::size_t nBuckets);

    /**
     * @brief Sets the rows that the find bar matched.
     *
     * Rows that do not exist and duplicates are ignored. Emits matchesChanged at once, because the find bar already
     * waits for a pause in typing.
     */
    void SetMatchProxyRows(std::vector<int> proxyRows);

    /**
     * @brief Sets the number of matches in each bucket.
     *
     * Use it instead of SetMatchProxyRows when there may be very many matches. The counts are kept and used again after
     * a rebuild. They are ignored if they are not exactly one for each bucket, which happens when the rail was resized
     * during the search.
     */
    void SetMatchBucketCounts(std::vector<uint32_t> perBucketCounts, uint32_t totalMatches);

    /** @brief Counts again after a short wait, so that many changes cause one pass. */
    void Rebuild();

    /** @brief Counts again at once. */
    void RebuildNow();

    [[nodiscard]] std::span<const Bucket> Buckets() const noexcept
    {
        return {mBuckets.data(), mBuckets.size()};
    }

    [[nodiscard]] std::size_t BucketCount() const noexcept
    {
        return mBuckets.size();
    }

    /** @brief The number of rows at the last count. */
    [[nodiscard]] int ProxyRowCount() const noexcept
    {
        return mProxyRowCount;
    }

    /**
     * @brief The most common level in a bucket, or the more severe one of two equally common levels.
     *
     * Gives Unknown for a bucket that is empty or does not exist.
     */
    [[nodiscard]] loglib::LogLevel DominantLevel(std::size_t bucket) const noexcept;

    /** @brief Index of the first Level column, or -1 if there is none. */
    [[nodiscard]] int LevelColumnIndex() const noexcept
    {
        return mLevelColumnIndex;
    }

    /** @brief Whether any bucket contains an anchor. */
    [[nodiscard]] bool HasAnchorTicks() const noexcept
    {
        return mAnchorBucketBitsSet > 0;
    }

    /** @brief Whether any bucket contains a find match. Matches on rows that are no longer shown do not count. */
    [[nodiscard]] bool HasMatchTicks() const noexcept
    {
        return mBucketedMatchCount > 0;
    }

    /** @brief The first row of a bucket, or -1 if it does not exist. */
    [[nodiscard]] int FirstProxyRowInBucket(std::size_t bucket) const noexcept;

    /** @brief The row at a height of the rail, where zero is the top. Gives -1 if no rows are shown. */
    [[nodiscard]] int ProxyRowForYPixel(int y, int railHeight) const noexcept;

signals:
    /** @brief The buckets changed. After Rebuild it comes with a short delay, and otherwise at once. */
    void bucketsChanged();

    /** @brief The find matches changed. */
    void matchesChanged();

    /** @brief The number of anchor colors in all buckets changed. Follow bucketsChanged to see every anchor change. */
    void anchorBucketsChanged();

private:
    // Handlers of the proxy's signals. All of them ask for a rebuild.
    void OnRowsInserted(const QModelIndex &parent, int first, int last);
    void OnRowsRemoved(const QModelIndex &parent, int first, int last);
    void OnModelReset();
    void OnLayoutChanged();
    void OnColumnsChanged();
    void OnEnumColumnsChanged();
    void OnAnchorChanged(const AnchorManager::Key &key);
    void OnAnchorsReset();

    /** @brief Counts everything again, without a signal. */
    void RebuildInternal();

    /** @brief Sets the anchor bits of every bucket from the LogTable rows in display order. */
    void MarkAnchors(std::span<const std::size_t> logRows);

    /** @brief Counts the matches again from mMatchProxyRows. */
    void RefreshMatchTicks();

    /** @brief Adds the rows of mMatchProxyRows to the buckets, whose match counts must be zero. */
    void FoldMatchTicksIntoBuckets();

    /**
     * @brief Puts the counts of SetMatchBucketCounts back after a rebuild, if the number of buckets is still the same.
     */
    void ApplyStoredMatchBucketCounts();

    /** @brief Starts the short wait before a rebuild. */
    void ScheduleRebuild();

    /** @brief Counts again when the wait is over and emits bucketsChanged. */
    void OnRebuildTimeout();

    /** @brief The bucket of a row, or -1 if there is none. */
    [[nodiscard]] int BucketForProxyRow(int proxyRow) const noexcept;

    /** @brief The level column that the log has now, or -1. */
    [[nodiscard]] int LevelColumnOfLog() const noexcept;

    /** @brief Emits anchorBucketsChanged if the number of anchor colors is not the previous one. */
    void EmitAnchorChangeIfDifferent(std::size_t previousBitsSet);

    QPointer<LogFilterModel> mProxyModel;
    QPointer<LogModel> mSourceModel;
    QPointer<AnchorManager> mAnchors;

    std::vector<Bucket> mBuckets;
    std::vector<int> mMatchProxyRows;

    /** @brief The counts from SetMatchBucketCounts. Either this or mMatchProxyRows is in use, never both. */
    std::vector<uint32_t> mMatchBucketCounts;

    /** @brief The exact number of matches that belongs to mMatchBucketCounts. */
    uint32_t mMatchBucketTotal = 0;

    /** @brief The number of rows at the last count. */
    int mProxyRowCount = 0;

    /** @brief The first Level column, or -1 if there is none. */
    int mLevelColumnIndex = -1;

    /** @brief The number of anchor colors in all buckets, which makes HasAnchorTicks quick. */
    std::size_t mAnchorBucketBitsSet = 0;

    /** @brief The number of matches in all buckets, which makes HasMatchTicks quick. */
    uint32_t mBucketedMatchCount = 0;

    /** @brief Runs OnRebuildTimeout after the short wait. */
    QTimer *mRebuildTimer = nullptr;
};

} // namespace logapp
