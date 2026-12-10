#include "loglib/parse/internal/static_parser_pipeline.hpp"

#include "loglib/parse/parser_options.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <thread>
#include <utility>

namespace loglib::internal
{

ResolvedPipelineSettings ResolvePipelineSettings(const ParserOptions &options)
{
    ResolvedPipelineSettings out;
    out.effectiveThreads = options.threads != 0
                               ? options.threads
                               : std::min(std::thread::hardware_concurrency(), DEFAULT_MAX_PARSE_THREADS);
    if (out.effectiveThreads == 0)
    {
        out.effectiveThreads = 1;
    }
    out.ntokens = size_t{2} * static_cast<size_t>(out.effectiveThreads);
    return out;
}

ContinuationSpliceOutcome SpliceCrossBatchContinuation(
    LogLine &heldLine, FileLineSource &source, KeyId targetKey, std::string_view leadingContinuationBytes
)
{
    if (targetKey == INVALID_KEY_ID)
    {
        return ContinuationSpliceOutcome::MissingTarget;
    }
    if (leadingContinuationBytes.empty())
    {
        return ContinuationSpliceOutcome::Ok;
    }
    CompactLogValue *slot = heldLine.FindCompactMutable(targetKey);
    if (slot == nullptr)
    {
        return ContinuationSpliceOutcome::MissingTarget;
    }
    if (slot->tag != CompactTag::OwnedString && slot->tag != CompactTag::Slice && slot->tag != CompactTag::Monostate)
    {
        return ContinuationSpliceOutcome::NonStringTarget;
    }

    // Avoid repeatedly copying records that span several batches.
    if (slot->tag == CompactTag::OwnedString)
    {
        std::string extension;
        extension.reserve(1 + leadingContinuationBytes.size());
        extension.push_back('\n');
        extension.append(leadingContinuationBytes);
        if (source.TryExtendOwnedString(slot->payload, slot->aux, extension))
        {
            slot->aux = static_cast<uint32_t>(static_cast<size_t>(slot->aux) + extension.size());
            return ContinuationSpliceOutcome::Ok;
        }
    }

    std::string joined;
    std::string_view current{};
    if (slot->tag != CompactTag::Monostate)
    {
        auto view = heldLine.PeekStringView(*slot);
        if (!view.has_value())
        {
            return ContinuationSpliceOutcome::NonStringTarget;
        }
        current = *view;
    }
    joined.reserve(current.size() + 1 + leadingContinuationBytes.size());
    joined.append(current);
    // A bare key= has no preceding content to separate.
    if (slot->tag != CompactTag::Monostate)
    {
        joined.push_back('\n');
    }
    joined.append(leadingContinuationBytes);

    const uint64_t offset = source.AppendOwnedBytes(joined);
    slot->tag = CompactTag::OwnedString;
    slot->payload = offset;
    slot->aux = static_cast<uint32_t>(joined.size());
    return ContinuationSpliceOutcome::Ok;
}

FileBatchDelivery::FileBatchDelivery(FileLineSource &source, BatchCoalescer &coalescer, size_t &nextLineNumber) noexcept
    : mSource(source), mCoalescer(coalescer), mNextLineNumber(nextLineNumber)
{
}

void FileBatchDelivery::Deliver(DecodedBatch parsed)
{
    // The rows of this batch borrow their fields from this arena, so the source takes it before any row moves on.
    mSource.AdoptFieldArena(std::move(parsed.fields));
    const size_t lineNumberDelta = mNextLineNumber - 1;
    if (lineNumberDelta != 0)
    {
        for (LogLine &line : parsed.lines)
        {
            line.ShiftLineId(lineNumberDelta);
        }
    }

    // Registration belongs to the sink thread and must follow AppendLineOffsets. Registering here would race readers
    // and may reference a terminating offset that is not appended yet.
    std::vector<MultiLineRecordSpan> spansThisBatch;
    if (!parsed.completedMultiLineSpans.empty())
    {
        spansThisBatch.reserve(parsed.completedMultiLineSpans.size());
        for (const auto &span : parsed.completedMultiLineSpans)
        {
            spansThisBatch.push_back(
                MultiLineRecordSpan{
                    .headerLineId = lineNumberDelta + span.headerPhysicalLine,
                    .lastLineId = lineNumberDelta + span.lastPhysicalLine,
                }
            );
        }
    }

    // Rebase the OwnedString offsets of this batch into the arena of the source. The delivery stage runs in order on
    // one thread, so this write is single-threaded.
    if (!parsed.ownedStringsArena.empty())
    {
        const uint64_t delta = mSource.AppendOwnedBytes(parsed.ownedStringsArena);
        for (LogLine &line : parsed.lines)
        {
            line.RebaseOwnedStringOffsets(delta);
        }
    }

    // Splice leading continuations before deciding whether the held record can be emitted.
    if (!parsed.leadingContinuationBytes.empty())
    {
        if (mHeld.has_value())
        {
            const ContinuationSpliceOutcome outcome = SpliceCrossBatchContinuation(
                mHeld->line, mSource, mHeld->continuationTargetKeyId, parsed.leadingContinuationBytes
            );
            if (outcome != ContinuationSpliceOutcome::Ok)
            {
                // Preserve the record and report the dropped bytes.
                parsed.errors.push_back(
                    ParsedLineError{
                        .relativeLine = 1,
                        .body = outcome == ContinuationSpliceOutcome::MissingTarget
                                    ? "Continuation lines dropped: target field is not present in the record."
                                    : "Continuation lines dropped: target field is not a string.",
                    }
                );
            }
            if (parsed.leadingContinuationLineCount > 0)
            {
                mHeld->lastLineIdx = lineNumberDelta + parsed.leadingContinuationLineCount - 1;
            }
        }
        else if (parsed.leadingContinuationLineCount > 0)
        {
            const size_t lastLine = lineNumberDelta + parsed.leadingContinuationLineCount;
            if (mOrphanRun.has_value())
            {
                mOrphanRun->lastLine = lastLine;
            }
            else
            {
                mOrphanRun = MakeOrphanedContinuationError(lineNumberDelta + 1, lastLine);
            }
        }
    }

    // A fresh record seals the held tail.
    const bool batchHasNewRecords = !parsed.lines.empty();
    std::optional<LogLine> heldLineToEmit;
    std::optional<MultiLineRecordSpan> heldSpanToEmit;
    size_t heldAbsoluteLineNumber = 0;
    if (batchHasNewRecords && mHeld.has_value())
    {
        heldAbsoluteLineNumber = mHeld->absoluteLineNumber;
        if (mHeld->lastLineIdx > mHeld->headerLineIdx)
        {
            heldSpanToEmit =
                MultiLineRecordSpan{.headerLineId = mHeld->headerLineIdx, .lastLineId = mHeld->lastLineIdx};
        }
        heldLineToEmit = std::move(mHeld->line);
        mHeld.reset();
    }

    // Build the absolute ParseErrors here so error and line numbering stay in lockstep with ShiftLineId above.
    auto moveErrorsInto = [&](std::vector<ParseError> &out) {
        if (parsed.errors.empty())
        {
            return;
        }
        out.reserve(out.size() + parsed.errors.size());
        for (auto &err : parsed.errors)
        {
            const std::uint64_t line = err.relativeLine + lineNumberDelta;
            out.push_back(ParseError{.firstLine = line, .lastLine = line, .message = std::move(err.body)});
        }
        parsed.errors.clear();
    };

    // Remove an open final record from this batch until it is sealed.
    std::optional<HeldTail> newHeld;
    if (batchHasNewRecords && parsed.lastRecordOpenForContinuation)
    {
        LogLine tailLine = std::move(parsed.lines.back());
        parsed.lines.pop_back();
        const size_t absoluteLine = tailLine.LineId() + 1; // Prime is 1-based
        const size_t headerAbs = lineNumberDelta + parsed.tailRecordHeaderPhysicalLine;
        const size_t lastAbs = lineNumberDelta + parsed.tailRecordLastPhysicalLine;
        newHeld = HeldTail{
            std::move(tailLine),
            parsed.continuationTargetKeyId,
            absoluteLine,
            headerAbs,
            lastAbs,
        };
    }

    RowBatch &pending = mCoalescer.Pending();
    mCoalescer.AddSeenKeys(parsed.firstSeenKeys);
    mCoalescer.AddConvertedTimeKeys(parsed.automaticTimeKeys);

    // Prime with the earliest record represented in this output.
    if (heldLineToEmit.has_value())
    {
        mCoalescer.Prime(heldAbsoluteLineNumber);
        pending.lines.push_back(std::move(*heldLineToEmit));
        if (heldSpanToEmit.has_value())
        {
            pending.multiLineSpans.push_back(*heldSpanToEmit);
        }
    }

    // Prime from the first emitted row, skipping leading errors, blanks, and continuations that emitted no row.
    if (!parsed.lines.empty())
    {
        const size_t firstAbsolute = mNextLineNumber + parsed.leadingContinuationLineCount;
        mCoalescer.Prime(firstAbsolute);
        pending.lines.insert(
            pending.lines.end(),
            std::make_move_iterator(parsed.lines.begin()),
            std::make_move_iterator(parsed.lines.end())
        );
    }
    if (!parsed.localLineOffsets.empty())
    {
        pending.localLineOffsets.insert(
            pending.localLineOffsets.end(),
            std::make_move_iterator(parsed.localLineOffsets.begin()),
            std::make_move_iterator(parsed.localLineOffsets.end())
        );
    }
    if (!spansThisBatch.empty())
    {
        pending.multiLineSpans.insert(
            pending.multiLineSpans.end(),
            std::make_move_iterator(spansThisBatch.begin()),
            std::make_move_iterator(spansThisBatch.end())
        );
    }
    if (mOrphanRun.has_value() && (batchHasNewRecords || !parsed.errors.empty()))
    {
        pending.errors.push_back(MakeOrphanedContinuationError(mOrphanRun->firstLine, mOrphanRun->lastLine));
        mOrphanRun.reset();
    }
    moveErrorsInto(pending.errors);

    mNextLineNumber += parsed.totalLineCount;

    mCoalescer.FlushIfDue(mNextLineNumber - 1);
    if (batchHasNewRecords)
    {
        mHeld = std::move(newHeld);
    }
}

void FileBatchDelivery::FlushHeld()
{
    if (mOrphanRun.has_value())
    {
        mCoalescer.Pending().errors.push_back(
            MakeOrphanedContinuationError(mOrphanRun->firstLine, mOrphanRun->lastLine)
        );
        mOrphanRun.reset();
    }
    if (mHeld.has_value())
    {
        const MultiLineRecordSpan span{mHeld->headerLineIdx, mHeld->lastLineIdx};
        const bool isMultiLine = span.lastLineId > span.headerLineId;

        RowBatch &pending = mCoalescer.Pending();
        mCoalescer.Prime(mHeld->absoluteLineNumber);
        pending.lines.push_back(std::move(mHeld->line));
        if (isMultiLine)
        {
            pending.multiLineSpans.push_back(span);
        }
        mHeld.reset();
    }
}

void FileBatchDelivery::Finish(bool wasCancelled)
{
    FlushHeld();
    mCoalescer.Finish(mNextLineNumber - 1, wasCancelled);
}

} // namespace loglib::internal
