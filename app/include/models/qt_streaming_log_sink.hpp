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
     * The caller starts the worker and sets the token in its ParserOptions. Pause ends, and what an earlier parse left
     * in the paused buffer is dropped.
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
     * Call it only after the worker has ended. It also empties the paused buffer.
     */
    void DropPendingBatches();

    /** @brief Whether a parse was armed and has not ended or been dropped. GUI thread. */
    [[nodiscard]] bool IsActive() const noexcept;

    /** @brief Holds back new batches in the paused buffer. GUI thread. */
    void Pause() noexcept;

    /** @brief Hands the paused buffer over as one batch and ends the pause. GUI thread. */
    void Resume();

    /** @brief Whether batches are held back. GUI thread. */
    [[nodiscard]] bool IsPaused() const noexcept;

    /** @brief The number of rows in the paused buffer. GUI thread. */
    [[nodiscard]] size_t PausedLineCount() const;

    /**
     * @brief The number of rows dropped from the paused buffer since Arm because of the retention cap.
     *
     * The status bar shows it, so rows lost in a long pause do not go unnoticed.
     */
    [[nodiscard]] uint64_t PausedDropCount() const noexcept;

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

    /** @brief Takes everything from the queue and hands it over, unless a newer parse has started. GUI thread. */
    void DrainGeneration(uint64_t gen);

    RowBatchReceiver &mReceiver;
    std::atomic<uint64_t> mGeneration{0};
    std::optional<loglib::StopSource> mStopSource;

    /** @brief Set on the GUI thread and read by the worker. */
    std::atomic<bool> mPaused{false};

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
