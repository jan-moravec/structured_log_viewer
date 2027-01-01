/**
 * @brief The GUI side of a parse: takes the rows that QtStreamingLogSink brings over from the worker thread.
 *
 * QtStreamingLogSink only moves batches between threads, so it needs no more of LogModel than this interface.
 */
#pragma once

#include <loglib/core/row_batch.hpp>

namespace loglib
{
class KeyIndex;
} // namespace loglib

namespace logapp
{

/** @brief Takes the rows and the end of a parse, on the GUI thread. */
class RowBatchReceiver
{
public:
    RowBatchReceiver() = default;
    RowBatchReceiver(const RowBatchReceiver &) = delete;
    RowBatchReceiver &operator=(const RowBatchReceiver &) = delete;
    RowBatchReceiver(RowBatchReceiver &&) = delete;
    RowBatchReceiver &operator=(RowBatchReceiver &&) = delete;

    /** @brief The keys that the parser gives its values. The worker thread calls this. */
    [[nodiscard]] virtual loglib::KeyIndex &StreamKeys() = 0;

    /** @brief Appends the rows of a batch. */
    virtual void AppendBatch(loglib::RowBatch batch) = 0;

    /** @brief Ends the parse. */
    virtual void EndStreaming(bool cancelled) = 0;

protected:
    /** @brief Receivers are never deleted through this interface. */
    ~RowBatchReceiver() = default;
};

} // namespace logapp
