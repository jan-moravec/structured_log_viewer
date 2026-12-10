#include "loglib/parse/internal/stream_record_writer.hpp"

#include "loglib/core/log_line.hpp"

#include <fmt/format.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib::internal
{

void SliceValuesOfRawLine(std::vector<CompactLogValue> &values, std::string &ownedArena, std::string_view rawLine)
{
    if (ownedArena.empty())
    {
        return;
    }
    const std::string_view arena(ownedArena);
    std::string kept;
    for (CompactLogValue &field : values)
    {
        if (field.tag != CompactTag::OwnedString)
        {
            continue;
        }
        const std::string_view text = arena.substr(field.payload, field.aux);
        const size_t position = text.empty() ? std::string_view::npos : rawLine.find(text);
        if (position != std::string_view::npos)
        {
            field = CompactLogValue::MakeSlice(position, field.aux).WithKey(field.Key());
            continue;
        }
        const uint64_t offset = kept.size();
        kept.append(text);
        field.payload = offset;
    }
    ownedArena = std::move(kept);
}

StreamRecordWriter::StreamRecordWriter(
    StreamLineSource &source,
    KeyIndex &keys,
    const ParserOptions &options,
    BatchCoalescer &coalescer,
    std::span<const KeyId> declaredKeys
)
    : mSource(source),
      mOptions(options),
      mCoalescer(coalescer),
      mTimeConversion(BuildTimeConversion(
          keys,
          options.columns,
          declaredKeys,
          options.defaultSourceTimeZone,
          options.referenceTime.value_or(ReadClock())
      )),
      mAssembler(/*keepRawText=*/true)
{
    mCoalescer.SetConvertedTimeKeys(ConvertedTimeKeys(mTimeConversion.specs));
    mScratch.EnsureTimeColumnCapacity(mTimeConversion.specs.size());
    mScratch.keyCache.autoTime.plan = &mTimeConversion.automatic;
}

std::chrono::system_clock::time_point StreamRecordWriter::ReadClock() const
{
    return mOptions.clock ? mOptions.clock() : std::chrono::system_clock::now();
}

void StreamRecordWriter::AnnounceSeenKeys()
{
    mCoalescer.AddSeenKeys(mScratch.keyCache.firstSeen);
    mScratch.keyCache.firstSeen.clear();
    const std::vector<KeyId> &timeKeys = mScratch.keyCache.autoTime.keyIds;
    if (timeKeys.size() != mAnnouncedTimeKeys)
    {
        mCoalescer.AddConvertedTimeKeys(timeKeys);
        mAnnouncedTimeKeys = timeKeys.size();
    }
}

void StreamRecordWriter::FlushOrphanRun()
{
    if (mOrphanRunFirstLine == 0)
    {
        return;
    }
    mCoalescer.Pending().errors.push_back(MakeOrphanedContinuationError(mOrphanRunFirstLine, mOrphanRunLastLine));
    mOrphanRunFirstLine = 0;
    mOrphanRunLastLine = 0;
}

void StreamRecordWriter::AddBlank()
{
    FlushOrphanRun();
    // Delay classifying blanks until another continuation arrives.
    mAssembler.AddBlank();
}

void StreamRecordWriter::AddDecodeError(size_t lineNumber, const std::string &message)
{
    FlushOrphanRun();
    mCoalescer.Pending().errors.push_back(
        ParseError{.firstLine = lineNumber, .lastLine = lineNumber, .message = message}
    );
}

void StreamRecordWriter::AddSkippedLine()
{
    FlushOrphanRun();
}

void StreamRecordWriter::AddContinuation(std::string_view line, size_t lineNumber)
{
    if (mAssembler.IsOpen())
    {
        FlushOrphanRun();
        mAssembler.AddContinuation(line, lineNumber, mOptions.maxLineBytes);
        return;
    }
    if (mOrphanRunFirstLine == 0)
    {
        mOrphanRunFirstLine = lineNumber;
    }
    mOrphanRunLastLine = lineNumber;
}

void StreamRecordWriter::AddHeader(
    std::string_view rawLine,
    std::vector<CompactLogValue> &values,
    std::string &ownedBytes,
    size_t lineNumber,
    KeyId target
)
{
    // A new header seals the previous record.
    FlushOrphanRun();
    CommitPending();

    mRecordRawText.assign(rawLine.data(), rawLine.size());
    mRecordOwnedBytes = std::move(ownedBytes);
    ownedBytes.clear();
    mRecordOpenedAt = std::chrono::steady_clock::now();
    mAssembler.Open(values, lineNumber, target);
}

void StreamRecordWriter::AddOversizedLine(size_t lineNumber)
{
    FlushOrphanRun();
    mCoalescer.Pending().errors.push_back(
        ParseError{
            .firstLine = lineNumber,
            .lastLine = lineNumber,
            .message = fmt::format("Line exceeds the {}-byte limit; dropped.", mOptions.maxLineBytes),
        }
    );
}

void StreamRecordWriter::PublishIfOlderThan(std::chrono::milliseconds maxAge)
{
    if (mAssembler.IsOpen() && std::chrono::steady_clock::now() - mRecordOpenedAt >= maxAge)
    {
        CommitPending();
    }
}

void StreamRecordWriter::Finish()
{
    FlushOrphanRun();
    CommitPending();
}

void StreamRecordWriter::CommitPending()
{
    if (!mAssembler.IsOpen())
    {
        return;
    }
    const size_t startLineNumber = mAssembler.FirstLine();

    if (!mAssembler.ContinuationText().empty())
    {
        const ContinuationSpliceOutcome outcome = mAssembler.JoinContinuation(mRecordOwnedBytes, std::string_view{});
        if (outcome == ContinuationSpliceOutcome::Ok)
        {
            mRecordRawText.append(mAssembler.RawContinuationText());
        }
        else
        {
            // Defensive: buffered targets should already be valid.
            const std::string_view reason = outcome == ContinuationSpliceOutcome::MissingTarget
                                                ? "target field is not present in the record"
                                                : "target field is not a string";
            mCoalescer.Pending().errors.push_back(
                ParseError{
                    .firstLine = startLineNumber,
                    .lastLine = startLineNumber,
                    .message = fmt::format("Continuation lines dropped: {}.", reason),
                }
            );
        }
    }
    // Trailing blanks remain between-record separators.
    const size_t dropped = mAssembler.DroppedContinuationLines();
    if (dropped > 0)
    {
        mCoalescer.Pending().errors.push_back(
            ParseError{
                .firstLine = startLineNumber,
                .lastLine = startLineNumber,
                .message = fmt::format(
                    "Continuation lines dropped ({} line{}): target field is not present in the record or is not a "
                    "string.",
                    dropped,
                    dropped == 1 ? "" : "s"
                ),
            }
        );
    }

    std::vector<CompactLogValue> recordValues;
    mAssembler.Close(recordValues);

    SliceValuesOfRawLine(recordValues, mRecordOwnedBytes, mRecordRawText);
    const size_t lineId = mSource.AppendLine(std::move(mRecordRawText), std::move(mRecordOwnedBytes));
    mRecordRawText.clear();
    mRecordOwnedBytes.clear();
    LogLine logLine(std::move(recordValues), mSource, lineId);
    if (!mOptions.referenceTime.has_value() && mCoalescer.Pending().lines.empty())
    {
        // Without a fixed reference time, every batch reads the clock again, so a stream that runs across New Year
        // gives the rows after it the new year. The first row of a batch refreshes the reference time of the time
        // columns.
        const auto now = ReadClock();
        for (TimeColumnSpec &spec : mTimeConversion.specs)
        {
            spec.referenceTime = now;
        }
        mTimeConversion.automatic.prototype.referenceTime = now;
        for (TimeColumnSpec &spec : mScratch.keyCache.autoTime.specs)
        {
            spec.referenceTime = now;
        }
    }
    // Promote only after all continuations have joined the record.
    mScratch.PromoteTimestamps(logLine, mTimeConversion.specs, std::string_view{});
    mCoalescer.Prime(startLineNumber);
    mCoalescer.Pending().lines.push_back(std::move(logLine));
}

} // namespace loglib::internal
