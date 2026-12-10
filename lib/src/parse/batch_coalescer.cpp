#include "loglib/parse/internal/batch_coalescer.hpp"

#include "loglib/core/key_index.hpp"
#include "loglib/core/stop_token.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <exception>
#include <string>
#include <utility>

namespace loglib::internal
{

ParseError MakeOrphanedContinuationError(size_t firstLine, size_t lastLine)
{
    if (firstLine == lastLine)
    {
        return ParseError{.firstLine = firstLine, .lastLine = lastLine, .message = "Orphaned continuation line."};
    }
    return ParseError{
        .firstLine = firstLine,
        .lastLine = lastLine,
        .message = fmt::format("{} orphaned continuation lines dropped.", lastLine - firstLine + 1),
    };
}

BatchCoalescer::BatchCoalescer(
    ParseSink &sink, KeyIndex &keys, size_t flushLines, std::chrono::milliseconds flushInterval
) noexcept
    : mSink(sink),
      mKeys(keys),
      mFlushLines(flushLines),
      mFlushInterval(flushInterval),
      mLastFlush(std::chrono::steady_clock::now())
{
}

void BatchCoalescer::Prime(size_t firstLineNumber) noexcept
{
    if (!mPrimed)
    {
        mPending.firstLineNumber = firstLineNumber;
        mPrimed = true;
    }
}

void BatchCoalescer::AddSeenKeys(std::span<const KeyId> ids)
{
    for (const KeyId id : ids)
    {
        if (id >= mAnnounced.size())
        {
            mAnnounced.resize(std::max<size_t>(static_cast<size_t>(id) + 1, mAnnounced.size() * 2), false);
        }
        if (!mAnnounced[id])
        {
            mAnnounced[id] = true;
            mPending.newKeys.emplace_back(mKeys.KeyOf(id));
        }
    }
}

bool BatchCoalescer::FlushIfDue(size_t lastLineNumber)
{
    const auto now = std::chrono::steady_clock::now();
    const bool sizeReached = mPending.lines.size() >= mFlushLines;
    const bool intervalReached = (now - mLastFlush) >= mFlushInterval;
    if (!sizeReached && !intervalReached)
    {
        return false;
    }
    // Threshold reached but nothing to ship: tick the timer and
    // skip rather than burden the sink with an empty batch.
    const bool hasContent = !mPending.lines.empty() || !mPending.errors.empty() || !mPending.newKeys.empty();
    if (!hasContent)
    {
        mLastFlush = now;
        return false;
    }

    Flush(lastLineNumber);
    return true;
}

void BatchCoalescer::Flush(size_t lastLineNumber)
{
    mPending.lastLineNumber = lastLineNumber;
    mPending.convertedTimeKeys = mConvertedTimeKeys;
    SendBatch(std::move(mPending));
    mPending = RowBatch{};
    mPrimed = false;
    mLastFlush = std::chrono::steady_clock::now();
}

void BatchCoalescer::Finish(size_t lastLineNumber, bool wasCancelled)
{
    const bool hasContent =
        mPrimed || !mPending.newKeys.empty() || !mPending.errors.empty() || !mPending.localLineOffsets.empty();
    if (hasContent)
    {
        if (!mPrimed)
        {
            Prime(lastLineNumber + 1);
        }
        mPending.lastLineNumber = lastLineNumber;
        mPending.convertedTimeKeys = mConvertedTimeKeys;
        SendBatch(std::move(mPending));
        mPending = RowBatch{};
        mPrimed = false;
    }
    else
    {
        RowBatch tail;
        tail.firstLineNumber = lastLineNumber + 1;
        tail.lastLineNumber = lastLineNumber;
        tail.convertedTimeKeys = mConvertedTimeKeys;
        SendBatch(std::move(tail));
    }
    mFinished = true;
    try
    {
        mSink.OnFinished(wasCancelled);
    }
    catch (...)
    {
        mSinkThrew = true;
        throw;
    }
}

void BatchCoalescer::FinishAfterException(size_t lastLineNumber, std::exception_ptr error)
{
    if (mSinkThrew || mFinished)
    {
        return;
    }
    try
    {
        std::rethrow_exception(std::move(error));
    }
    catch (const OperationCancelled &)
    {
        Finish(lastLineNumber, true);
    }
    catch (const std::exception &ex)
    {
        mPending.errors.push_back(ParseError{.message = std::string("Streaming parse failed: ") + ex.what()});
        Finish(lastLineNumber, false);
    }
    catch (...)
    {
        mPending.errors.push_back(ParseError{.message = "Streaming parse failed: unknown exception"});
        Finish(lastLineNumber, false);
    }
}

void BatchCoalescer::AddConvertedTimeKeys(std::span<const KeyId> ids)
{
    for (const KeyId id : ids)
    {
        const auto position = std::ranges::lower_bound(mConvertedTimeKeys, id);
        if (position == mConvertedTimeKeys.end() || *position != id)
        {
            mConvertedTimeKeys.insert(position, id);
        }
    }
}

void BatchCoalescer::SendBatch(RowBatch batch)
{
    try
    {
        mSink.OnBatch(std::move(batch));
    }
    catch (...)
    {
        mSinkThrew = true;
        throw;
    }
}

void FinishWithError(ParseSink &sink, ParseError error, size_t linesRead)
{
    sink.OnStarted();
    // Finish sends the batch whatever is pending, so the flush thresholds never apply.
    BatchCoalescer coalescer(sink, sink.Keys(), 1, std::chrono::milliseconds(0));
    coalescer.Pending().errors.push_back(std::move(error));
    coalescer.Finish(linesRead, /*wasCancelled=*/false);
}

} // namespace loglib::internal
