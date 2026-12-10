#include "loglib/parse/internal/static_parser_pipeline.hpp"

#include "loglib/parse/parser_options.hpp"

#include <algorithm>
#include <cstddef>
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

    // The lines of the batch before its first header go to the held record when there is one, and are orphaned
    // otherwise. The errors of orphan runs are collected here and merged with the errors of the batch below.
    std::vector<ParseError> orphanErrors;
    if (mHeld.has_value())
    {
        if (!parsed.leadingContinuationBytes.empty())
        {
            const ContinuationSpliceOutcome outcome = SpliceCrossBatchContinuation(
                mHeld->line, mSource, mHeld->continuationTargetKeyId, parsed.leadingContinuationBytes
            );
            if (outcome != ContinuationSpliceOutcome::Ok)
            {
                // Preserve the record and report the dropped bytes.
                parsed.errors.push_back(
                    ParseError{
                        .firstLine = 1,
                        .lastLine = 1,
                        .message = outcome == ContinuationSpliceOutcome::MissingTarget
                                       ? "Continuation lines dropped: target field is not present in the record."
                                       : "Continuation lines dropped: target field is not a string.",
                    }
                );
            }
            mHeld->lastLineIdx = lineNumberDelta + parsed.leadingContinuationLineCount - 1;
        }
    }
    else
    {
        if (parsed.endsOpenOrphanRun)
        {
            EndOrphanRun(orphanErrors);
        }
        for (const DecodedBatch::LeadingRun &run : parsed.leadingRuns)
        {
            const size_t firstLine = lineNumberDelta + run.firstLine;
            const size_t lastLine = lineNumberDelta + run.lastLine;
            if (mOrphanRun.has_value())
            {
                mOrphanRun->lastLine = lastLine;
                mOrphanRun->lines += run.lines;
            }
            else
            {
                mOrphanRun = OpenOrphanRun{.firstLine = firstLine, .lastLine = lastLine, .lines = run.lines};
            }
            if (run.endedInBatch)
            {
                EndOrphanRun(orphanErrors);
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

    // Errors are sent in the order of their first line. The errors of the batch are in that order already, and the
    // errors of orphan runs and of a failed splice are merged in.
    const auto moveErrorsInto = [&](std::vector<ParseError> &out) {
        if (parsed.errors.empty() && orphanErrors.empty())
        {
            return;
        }
        const size_t sentBefore = out.size();
        out.reserve(out.size() + parsed.errors.size() + orphanErrors.size());
        std::ranges::move(orphanErrors, std::back_inserter(out));
        for (ParseError &error : parsed.errors)
        {
            error.firstLine += lineNumberDelta;
            error.lastLine += lineNumberDelta;
            out.push_back(std::move(error));
        }
        parsed.errors.clear();
        std::ranges::stable_sort(
            out.begin() + static_cast<std::ptrdiff_t>(sentBefore), out.end(), {}, &ParseError::firstLine
        );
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
            .line = std::move(tailLine),
            .continuationTargetKeyId = parsed.continuationTargetKeyId,
            .absoluteLineNumber = absoluteLine,
            .headerLineIdx = headerAbs,
            .lastLineIdx = lastAbs,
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
    moveErrorsInto(pending.errors);

    mNextLineNumber += parsed.totalLineCount;

    mCoalescer.FlushIfDue(mNextLineNumber - 1);
    if (batchHasNewRecords)
    {
        mHeld = std::move(newHeld);
    }
}

void FileBatchDelivery::EndOrphanRun(std::vector<ParseError> &errors)
{
    if (mOrphanRun.has_value())
    {
        errors.push_back(MakeOrphanedContinuationError(mOrphanRun->firstLine, mOrphanRun->lastLine, mOrphanRun->lines));
        mOrphanRun.reset();
    }
}

void FileBatchDelivery::FlushHeld()
{
    EndOrphanRun(mCoalescer.Pending().errors);
    if (mHeld.has_value())
    {
        const MultiLineRecordSpan span{.headerLineId = mHeld->headerLineIdx, .lastLineId = mHeld->lastLineIdx};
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
