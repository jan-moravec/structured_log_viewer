#include "loglib/parse/internal/static_parser_pipeline.hpp"

#include "loglib/parse/parser_options.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace loglib::internal
{

namespace
{

/** Moves the elements of from to the end of to. When to is empty it takes the memory over instead. */
template <class T> void MoveToEnd(std::vector<T> &to, std::vector<T> &&from)
{
    if (to.empty())
    {
        to = std::move(from);
        return;
    }
    to.insert(to.end(), std::make_move_iterator(from.begin()), std::make_move_iterator(from.end()));
}

} // namespace

ResolvedPipelineSettings ResolvePipelineSettings(const ParserOptions &options, size_t fileBytes)
{
    // Several parts per thread keep the threads busy to the end of the file. Below the smallest size the work of
    // handing over a part shows.
    constexpr size_t PARTS_PER_THREAD = 4;
    constexpr size_t MIN_PART_BYTES = size_t{128} * 1024;

    ResolvedPipelineSettings out;
    out.effectiveThreads = options.threads != 0
                               ? std::min(options.threads, MAX_PARSE_THREADS)
                               : std::min(std::thread::hardware_concurrency(), DEFAULT_MAX_PARSE_THREADS);
    if (out.effectiveThreads == 0)
    {
        out.effectiveThreads = 1;
    }
    out.ntokens = size_t{2} * static_cast<size_t>(out.effectiveThreads);
    if (options.batchSizeBytes != 0)
    {
        out.batchBytes = options.batchSizeBytes;
        out.partBytes = options.batchSizeBytes;
    }
    else
    {
        const size_t partCount = PARTS_PER_THREAD * static_cast<size_t>(out.effectiveThreads);
        out.batchBytes = DEFAULT_PARSE_BATCH_BYTES;
        out.partBytes = std::clamp(fileBytes / partCount, MIN_PART_BYTES, DEFAULT_PARSE_BATCH_BYTES);
    }
    return out;
}

FileBatchDelivery::FileBatchDelivery(
    FileLineSource &source,
    BatchCoalescer &coalescer,
    size_t &nextLineNumber,
    const TimeConversion &timeConversion,
    const TimeZoneContext &zone,
    std::chrono::system_clock::time_point now
)
    : mSource(source),
      mCoalescer(coalescer),
      mNextLineNumber(nextLineNumber),
      mTimeConversion(timeConversion),
      mAssembler(coalescer.Pending().errors)
{
    mScratch.EnsureTimeColumnCapacity(timeConversion.specs.size());
    mScratch.keyCache.autoTime.plan = &timeConversion.automatic;
    mScratch.zone = zone;
    mScratch.now = now;
}

void FileBatchDelivery::LearnAutomaticTimeKeys(std::span<const KeyId> keys)
{
    WorkerAutoTime &automatic = mScratch.keyCache.autoTime;
    if (automatic.plan == nullptr)
    {
        return;
    }
    for (const KeyId id : keys)
    {
        if (!std::ranges::binary_search(automatic.keyIds, id))
        {
            automatic.Add(id);
        }
    }
}

void FileBatchDelivery::ReplayLeadingEvents(const DecodedBatch &parsed, size_t lineNumberDelta)
{
    if (parsed.leadingEvents.empty())
    {
        return;
    }
    const std::span<const char> fileBytes = mSource.StableBytes();
    std::vector<ParseError> &errors = mCoalescer.Pending().errors;
    for (const DecodedBatch::LeadingEvent &event : parsed.leadingEvents)
    {
        const size_t line = lineNumberDelta + event.line;
        switch (event.kind)
        {
        case DecodedBatch::LeadingEvent::Kind::Blank:
            for (size_t i = 0; i < event.count; ++i)
            {
                mAssembler.AddBlank();
            }
            break;
        case DecodedBatch::LeadingEvent::Kind::Continuation:
            mAssembler.AddContinuation(std::string_view(fileBytes.data() + event.offset, event.count), line);
            break;
        case DecodedBatch::LeadingEvent::Kind::Error:
            mAssembler.EndRun();
            errors.push_back(ParseError{.firstLine = line, .lastLine = line, .message = event.message});
            break;
        case DecodedBatch::LeadingEvent::Kind::Skip:
            mAssembler.EndRun();
            break;
        }
    }
}

void FileBatchDelivery::SealOpenRecord()
{
    if (!mAssembler.IsOpen())
    {
        return;
    }
    const std::span<const char> fileBytes = mSource.StableBytes();
    // The assembler keeps continuation text only when the target field is text, so the join cannot fail.
    [[maybe_unused]] const ContinuationSpliceOutcome outcome =
        mAssembler.JoinContinuation(mOpenRecordBytes, std::string_view(fileBytes.data(), fileBytes.size()));
    assert(outcome == ContinuationSpliceOutcome::Ok);
    const size_t firstLine = mAssembler.FirstLine();
    const size_t lastLine = mAssembler.LastLine();
    std::vector<CompactLogValue> values;
    mAssembler.Close(values);

    if (!mOpenRecordBytes.empty())
    {
        const uint64_t delta = mSource.AppendOwnedBytes(mOpenRecordBytes);
        RebaseOwnedStringOffsets(values.data(), values.size(), delta);
        mOpenRecordBytes.clear();
    }
    LogLine line(std::move(values), mSource, firstLine - 1);
    // Convert only after all continuation lines have joined the record.
    mScratch.PromoteTimestamps(line, mTimeConversion.specs, std::string_view{});

    RowBatch &pending = mCoalescer.Pending();
    mCoalescer.Prime(firstLine);
    pending.lines.push_back(std::move(line));
    if (lastLine > firstLine)
    {
        pending.multiLineSpans.push_back(
            MultiLineRecordSpan{.headerLineId = firstLine - 1, .lastLineId = lastLine - 1}
        );
    }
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
        for (MultiLineRecordSpan &span : parsed.completedMultiLineSpans)
        {
            span.headerLineId += lineNumberDelta;
            span.lastLineId += lineNumberDelta;
        }
    }

    // Rebase the OwnedString offsets of this batch into the arena of the source. The delivery stage runs in order on
    // one thread, so this write is single-threaded.
    if (!parsed.ownedStringsArena.empty())
    {
        const uint64_t delta = mSource.AppendOwnedBytes(parsed.ownedStringsArena);
        for (const size_t row : parsed.rowsWithOwnedStrings)
        {
            parsed.lines[row].RebaseOwnedStringOffsets(delta);
        }
    }

    mCoalescer.AddSeenKeys(parsed.firstSeenKeys);
    mCoalescer.AddConvertedTimeKeys(parsed.automaticTimeKeys);
    LearnAutomaticTimeKeys(parsed.automaticTimeKeys);

    // The lines before the first header go to the open record of the previous batches, or are dropped.
    ReplayLeadingEvents(parsed, lineNumberDelta);
    if (parsed.hasHeader)
    {
        // The first header seals the record that was carried, and its row goes out before the rows of this batch.
        mAssembler.EndRun();
        SealOpenRecord();
        mAssembler.Adopt(std::move(parsed.openRecord), lineNumberDelta);
        mOpenRecordBytes = std::move(parsed.openRecordBytes);
    }

    // Registration of the spans belongs to the sink thread and must follow AppendLineOffsets. Registering here would
    // race readers and may reference a terminating offset that is not appended yet.
    RowBatch &pending = mCoalescer.Pending();
    if (!parsed.lines.empty())
    {
        mCoalescer.Prime(parsed.lines.front().LineId() + 1);
    }
    MoveToEnd(pending.lines, std::move(parsed.lines));
    MoveToEnd(pending.localLineOffsets, std::move(parsed.localLineOffsets));
    if (!parsed.completedMultiLineSpans.empty())
    {
        pending.multiLineSpans.insert(
            pending.multiLineSpans.end(), parsed.completedMultiLineSpans.begin(), parsed.completedMultiLineSpans.end()
        );
    }
    // The errors of the batch come after the errors of the replayed lines, because they are on later lines.
    for (ParseError &error : parsed.errors)
    {
        error.firstLine += lineNumberDelta;
        error.lastLine += lineNumberDelta;
        pending.errors.push_back(std::move(error));
    }

    mNextLineNumber += parsed.totalLineCount;

    if (parsed.endsBatch)
    {
        mCoalescer.FlushIfDue(mNextLineNumber - 1);
    }
}

void FileBatchDelivery::FlushOpenRecord()
{
    mAssembler.EndRun();
    SealOpenRecord();
}

void FileBatchDelivery::Finish(bool wasCancelled)
{
    FlushOpenRecord();
    mCoalescer.Finish(mNextLineNumber - 1, wasCancelled);
}

} // namespace loglib::internal
