/**
 * @brief The bridge between a parse worker and the GUI thread.
 *
 * Loglib calls a ParseSink on the thread that parses, but a Qt model may only change on the GUI thread.
 * QtStreamingLogSink is the sink that LogModel gives to every parse. It knows its receiver only as a RowBatchReceiver.
 */
#pragma once

#include "models/bounded_batch_queue.hpp"

#include <loglib/core/stop_token.hpp>
#include <loglib/parse/parse_sink.hpp>

#include <QObject>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace logapp
{

class RowBatchReceiver;

/**
 * @brief Passes the callbacks of a parse from a worker thread to a RowBatchReceiver on the GUI thread.
 *
 * The worker puts its batches into a bounded queue, and one lambda at a time drains the queue on the GUI thread. The
 * generation and the stop source belong to the GUI thread.
 *
 * When PENDING_CAPACITY_DEFAULT batches are waiting, OnBatch blocks the worker. That blocks the stages of the parse
 * behind it, so the parser runs at the pace of the GUI and the queue does not grow without limit. RequestStop stops the
 * parse and wakes a blocked worker, so it returns at once.
 *
 * While a live tail is paused, the batches go to a separate buffer instead of the queue, and Resume hands them over as
 * one. The buffer is bounded by the retention cap, so a source that keeps writing during a long pause does not use up
 * the memory.
 *
 * There are two reasons for a pause, and they do not know of each other. Pause and Resume are for the user. Hold and
 * Release are for code that reads the rows on another thread, such as an export. While somebody holds the rows, this
 * class calls nothing of the receiver: rows go to the buffer, and the end of the parse waits too.
 */
class QtStreamingLogSink : public QObject, public loglib::ParseSink
{
    Q_OBJECT

public:
    /**
     * @brief The number of batches that may wait for the GUI thread.
     *
     * A batch of a file is about 1 MiB of text, and the parser reads several of them in a millisecond. With too little
     * room it waits for the GUI thread most of the time. With too much, one drain appends so many rows that the window
     * stops reacting for longer.
     */
    static constexpr std::size_t PENDING_CAPACITY_DEFAULT = 64;

    /**
     * @brief Creates a sink for a receiver.
     *
     * Before the receiver goes away, end the worker and call DropPendingBatches, as the destructor of LogModel does.
     *
     * Only tests pass a pendingCapacity. A small one lets them block the worker with a few batches.
     */
    explicit QtStreamingLogSink(
        RowBatchReceiver &receiver, QObject *parent = nullptr, std::size_t pendingCapacity = PENDING_CAPACITY_DEFAULT
    );
    ~QtStreamingLogSink() override = default;

    /**
     * @brief Prepares the sink for a new parse and returns the token that stops it. GUI thread.
     *
     * The caller starts the worker and sets the token in its ParserOptions. Every pause and hold ends, and what an
     * earlier parse left in the paused buffer is dropped.
     */
    loglib::StopToken Arm();

    /**
     * @brief Asks the parse to stop and returns at once. GUI thread.
     *
     * Batches that the worker still delivers are accepted. Call DropPendingBatches after the worker has ended.
     */
    void RequestStop();

    /**
     * @brief Ends the current parse for good, so calls already queued to the GUI thread do nothing. GUI thread.
     *
     * Call it only after the worker has ended. It also empties the paused buffer and ends every pause and hold.
     */
    void DropPendingBatches();

    /** @brief Whether a parse was armed and has not ended or been dropped. GUI thread. */
    [[nodiscard]] bool IsActive() const noexcept;

    /** @brief Holds back new batches in the paused buffer, because the user wants it. GUI thread. */
    void Pause() noexcept;

    /** @brief Ends the pause of the user. Hands the paused buffer over as one batch, if nobody holds the rows. */
    void Resume();

    /**
     * @brief Keeps the rows of the receiver as they are until Release, so that another thread can read them. GUI
     * thread.
     *
     * Batches that arrived before are handed over first. Several callers can hold the rows at the same time.
     *
     * @return The value for Release. It is the same for all holds of one parse.
     */
    [[nodiscard]] std::uint64_t Hold();

    /**
     * @brief Ends one hold. GUI thread.
     *
     * After the last one the paused buffer is handed over, unless the user paused too. If the parse has ended
     * meanwhile, the receiver learns that soon after. Does nothing if another parse was armed since Hold.
     */
    void Release(std::uint64_t hold);

    /** @brief Whether the hold is still in effect. It ends early if the parse is stopped or replaced. GUI thread. */
    [[nodiscard]] bool IsHeldBy(std::uint64_t hold) const noexcept;

    /** @brief Whether anybody holds the rows. GUI thread. */
    [[nodiscard]] bool IsHeld() const noexcept
    {
        return mHolds > 0;
    }

    /** @brief Whether batches are held back, for the user or for a hold. GUI thread. */
    [[nodiscard]] bool IsPaused() const noexcept;

    /** @brief Whether the user paused. GUI thread. */
    [[nodiscard]] bool IsPausedByUser() const noexcept
    {
        return mPausedByUser;
    }

    /** @brief The number of rows in the paused buffer. GUI thread. */
    [[nodiscard]] size_t PausedLineCount() const;

    /**
     * @brief The number of rows dropped from the paused buffer since Arm because of the retention cap.
     *
     * The status bar shows it, so rows lost in a long pause do not go unnoticed.
     */
    [[nodiscard]] uint64_t PausedDropCount() const noexcept;

    /** @brief The part of PausedDropCount that was dropped since the first of the current holds, or the last ones. */
    [[nodiscard]] uint64_t DropCountSinceHold() const noexcept;

    /** @brief Limits the rows in the paused buffer. Zero means no limit. */
    void SetRetentionCap(size_t cap) noexcept;

    /** @brief Drops the oldest rows of the paused buffer until at most maxBufferedLines are left. GUI thread. */
    void TrimPausedBufferTo(size_t maxBufferedLines);

    /**
     * @brief Takes the paused buffer as one batch and ends the pause.
     *
     * LogModel uses it when it stops a stream, so rows that were already parsed still reach the table.
     *
     * @return Nothing if the buffer was empty.
     */
    std::optional<loglib::RowBatch> TakePausedBuffer();

    /**
     * @brief Hands over the batches that are still in the queue. GUI thread.
     *
     * Normally a queued call does this. A worker can end after it added a batch and before it queued that call, so
     * LogModel calls this when it stops a stream.
     */
    void DrainNow();

    /** @brief The number of batches that fit in the queue. */
    [[nodiscard]] std::size_t PendingCapacity() const noexcept;

    /**
     * @brief The number of batches lost since Arm because the queue was full when the parse was stopped.
     *
     * LogModel reports it with the parse errors, so missing rows do not go unnoticed.
     */
    [[nodiscard]] std::size_t BatchesDroppedDuringShutdown() const noexcept;

    /** @brief The keys of the receiver. Any thread may call this. */
    loglib::KeyIndex &Keys() override;

    void OnBatch(loglib::RowBatch batch) override;
    void OnFinished(bool cancelled) override;

    /**
     * @brief Whether the parser has called OnFinished since Arm. Any thread may call this.
     *
     * When a parse throws, the worker uses it to finish the sink exactly once.
     */
    [[nodiscard]] bool OnFinishedCalled() const noexcept
    {
        return mOnFinishedCalled.load(std::memory_order_acquire);
    }

private:
    /** @brief Joins batches into one. The result starts at the line number of the first batch. */
    static loglib::RowBatch CoalesceLocked(std::vector<loglib::RowBatch> batches);

    /** @brief The number of rows in the paused buffer. The caller holds mPausedMutex. */
    size_t PausedLineCountLocked() const;

    /** @brief Ends the pause and hands over all rows that waited, in their order. GUI thread. */
    void HandOverPausedRows();

    /** @brief Forgets who paused. GUI thread. */
    void ForgetPause() noexcept;

    /**
     * @brief Drops the oldest rows of the paused buffer until at most maxBufferedLines are left, and returns how many
     * went. New keys of dropped rows stay in the buffer. The caller holds mPausedMutex.
     */
    size_t DropOldestLocked(size_t maxBufferedLines);

    /** @brief Takes everything from the queue and hands it over, unless a newer parse has started. GUI thread. */
    void DrainGeneration(uint64_t gen);

    /** @brief Tells the receiver that the parse is over, unless a newer one has started. A hold delays it. */
    void Finish(uint64_t gen, bool cancelled);

    RowBatchReceiver &mReceiver;
    std::atomic<uint64_t> mGeneration{0};
    std::optional<loglib::StopSource> mStopSource;

    /** @brief Whether batches go to the paused buffer. Set on the GUI thread and read by the worker. */
    std::atomic<bool> mPaused{false};

    /** @brief Whether the user is a reason for the pause. GUI thread. */
    bool mPausedByUser = false;

    /** @brief How many callers of Hold there are, which are the other reason for the pause. GUI thread. */
    int mHolds = 0;

    /** @brief The value of PausedDropCount when the first hold began. GUI thread. */
    std::uint64_t mDropCountAtHold = 0;

    /** @brief Set if the parse ended during a hold. The value tells whether it was cancelled. GUI thread. */
    std::optional<bool> mFinishAfterHold;

    /** @brief The limit of the paused buffer in rows, or zero for none. */
    std::atomic<size_t> mRetentionCap{0};

    /** @brief The rows dropped from the paused buffer since Arm. */
    std::atomic<uint64_t> mPausedDropCount{0};

    /** @brief Guards mPausedBatches, which the worker fills and the GUI thread empties. */
    mutable std::mutex mPausedMutex;
    std::vector<loglib::RowBatch> mPausedBatches;

    /** @brief The batches on their way to the GUI thread. */
    logapp::BoundedBatchQueue mPending;

    /**
     * @brief Set while a call to drain the queue is on its way to the GUI thread. It lets one call serve many batches.
     */
    std::atomic<bool> mDrainScheduled{false};

    /** @brief Set by OnFinished on the worker thread and cleared by Arm. */
    std::atomic<bool> mOnFinishedCalled{false};

    /** @brief Set by Arm, and cleared when the parse ends or DropPendingBatches runs. GUI thread. */
    bool mActive = false;
};

} // namespace logapp
