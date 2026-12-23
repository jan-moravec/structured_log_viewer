#include "loglib/parse/internal/record_assembler.hpp"

#include <fmt/format.h>

#include <cassert>
#include <cstdint>
#include <span>
#include <string>
#include <utility>

namespace loglib::internal
{

ContinuationSpliceOutcome ExtendContinuationTarget(
    std::vector<CompactLogValue> &values,
    std::string &ownedArena,
    KeyId targetKey,
    std::string_view continuationBytes,
    std::string_view mmapBytes
)
{
    if (targetKey == INVALID_KEY_ID)
    {
        return ContinuationSpliceOutcome::MissingTarget;
    }
    if (continuationBytes.empty())
    {
        return ContinuationSpliceOutcome::Ok;
    }

    for (CompactLogValue &v : values)
    {
        if (v.Key() != targetKey)
        {
            continue;
        }
        switch (v.tag)
        {
        case CompactTag::OwnedString:
        {
            const uint64_t offset = v.payload;
            const uint32_t length = v.aux;
            if (offset + length == ownedArena.size())
            {
                ownedArena.append(continuationBytes.data(), continuationBytes.size());
                v.aux = static_cast<uint32_t>(static_cast<size_t>(length) + continuationBytes.size());
            }
            else
            {
                // Reserve before self-appending: reallocation would invalidate the source pointer, and overlap safety
                // is not guaranteed.
                ownedArena.reserve(ownedArena.size() + length + continuationBytes.size());
                const uint64_t newOffset = ownedArena.size();
                ownedArena.append(ownedArena.data() + offset, length);
                ownedArena.append(continuationBytes.data(), continuationBytes.size());
                v.payload = newOffset;
                v.aux = static_cast<uint32_t>(static_cast<size_t>(length) + continuationBytes.size());
            }
            return ContinuationSpliceOutcome::Ok;
        }
        case CompactTag::Monostate:
        {
            // A bare key= has no preceding content to separate.
            std::string_view bytes = continuationBytes;
            if (!bytes.empty() && bytes.front() == '\n')
            {
                bytes.remove_prefix(1);
            }
            v.tag = CompactTag::OwnedString;
            v.payload = ownedArena.size();
            v.aux = static_cast<uint32_t>(bytes.size());
            ownedArena.append(bytes.data(), bytes.size());
            return ContinuationSpliceOutcome::Ok;
        }
        case CompactTag::Slice:
        {
            // Copy the slice out before extending it.
            const uint64_t offset = v.payload;
            const uint32_t length = v.aux;
            if (mmapBytes.empty() || offset + length > mmapBytes.size())
            {
                return ContinuationSpliceOutcome::NonStringTarget;
            }
            const uint64_t newOffset = ownedArena.size();
            ownedArena.append(mmapBytes.data() + offset, length);
            ownedArena.append(continuationBytes.data(), continuationBytes.size());
            v.tag = CompactTag::OwnedString;
            v.payload = newOffset;
            v.aux = static_cast<uint32_t>(static_cast<size_t>(length) + continuationBytes.size());
            return ContinuationSpliceOutcome::Ok;
        }
        case CompactTag::DictRef:
        case CompactTag::Int64:
        case CompactTag::Uint64:
        case CompactTag::Double:
        case CompactTag::Bool:
        case CompactTag::Timestamp:
            return ContinuationSpliceOutcome::NonStringTarget;
        }
        return ContinuationSpliceOutcome::NonStringTarget;
    }
    return ContinuationSpliceOutcome::MissingTarget;
}

ContinuationSpliceOutcome CheckContinuationTarget(std::span<const CompactLogValue> values, KeyId targetKey)
{
    if (targetKey == INVALID_KEY_ID)
    {
        return ContinuationSpliceOutcome::MissingTarget;
    }
    for (const CompactLogValue &value : values)
    {
        if (value.Key() != targetKey)
        {
            continue;
        }
        switch (value.tag)
        {
        case CompactTag::OwnedString:
        case CompactTag::Monostate:
        case CompactTag::Slice:
            return ContinuationSpliceOutcome::Ok;
        case CompactTag::DictRef:
        case CompactTag::Int64:
        case CompactTag::Uint64:
        case CompactTag::Double:
        case CompactTag::Bool:
        case CompactTag::Timestamp:
            return ContinuationSpliceOutcome::NonStringTarget;
        }
        return ContinuationSpliceOutcome::NonStringTarget;
    }
    return ContinuationSpliceOutcome::MissingTarget;
}

ParseError MakeOrphanedContinuationError(size_t firstLine, size_t lastLine, size_t count)
{
    return ParseError{
        .firstLine = firstLine,
        .lastLine = lastLine,
        .message = fmt::format("{} orphaned continuation line{} dropped.", count, count == 1 ? "" : "s"),
    };
}

namespace
{

/** The error of a run of dropped continuation lines. */
ParseError MakeRunError(DropCause cause, size_t firstLine, size_t lastLine, size_t lines, size_t maxRecordBytes)
{
    if (cause == DropCause::Orphaned)
    {
        return MakeOrphanedContinuationError(firstLine, lastLine, lines);
    }
    std::string reason;
    switch (cause)
    {
    case DropCause::MissingTarget:
        reason = "target field is not present in the record";
        break;
    case DropCause::NotText:
        reason = "target field is not a string";
        break;
    case DropCause::ByteLimit:
        reason = fmt::format("the record reached the {}-byte limit", maxRecordBytes);
        break;
    case DropCause::Orphaned:
        break;
    }
    return ParseError{
        .firstLine = firstLine,
        .lastLine = lastLine,
        .message = fmt::format("{} continuation line{} dropped: {}.", lines, lines == 1 ? "" : "s", reason),
    };
}

} // namespace

RecordAssembler::RecordAssembler(std::vector<ParseError> &errors, size_t maxRecordBytes, bool keepRawText) noexcept
    : mErrors(errors), mMaxRecordBytes(maxRecordBytes), mKeepRawText(keepRawText)
{
}

void RecordAssembler::Open(std::vector<CompactLogValue> &values, size_t firstLine, KeyId target)
{
    EndRun();
    mValues.clear();
    mValues.swap(values);
    mOpen = true;
    mHeaderWithoutTarget = false;
    mByteLimitReached = false;
    mFirstLine = firstLine;
    mLastLine = firstLine;
    mTarget = target;
    mStatusKnown = false;
    mPendingBlanks = 0;
    mContinuation.clear();
    mRawText.clear();
}

void RecordAssembler::NoteHeaderWithoutTarget()
{
    EndRun();
    mHeaderWithoutTarget = true;
}

void RecordAssembler::EnsureTargetStatus() const
{
    if (mStatusKnown)
    {
        return;
    }
    mTargetStatus = CheckContinuationTarget(mValues, mTarget);
    mAccepts = mTargetStatus == ContinuationSpliceOutcome::Ok;
    mStatusKnown = true;
}

void RecordAssembler::AddBlank()
{
    if (mOpen)
    {
        EnsureTargetStatus();
        if (mAccepts)
        {
            ++mPendingBlanks;
        }
    }
}

void RecordAssembler::Drop(DropCause cause, size_t lineNumber)
{
    // The cause only changes when a record opens or closes or a header has no target, and each of them ends the run.
    assert(mRun.lines == 0 || mRun.cause == cause);
    if (mRun.lines == 0)
    {
        mRun = Run{.cause = cause, .firstLine = lineNumber, .lastLine = lineNumber, .lines = 1};
        return;
    }
    mRun.lastLine = lineNumber;
    ++mRun.lines;
}

void RecordAssembler::EndRun()
{
    if (mRun.lines == 0)
    {
        return;
    }
    mErrors.push_back(MakeRunError(mRun.cause, mRun.firstLine, mRun.lastLine, mRun.lines, mMaxRecordBytes));
    mRun = Run{};
}

bool RecordAssembler::AddContinuation(std::string_view line, size_t lineNumber)
{
    if (!mOpen)
    {
        Drop(mHeaderWithoutTarget ? DropCause::MissingTarget : DropCause::Orphaned, lineNumber);
        return false;
    }
    EnsureTargetStatus();
    if (mAccepts && mContinuation.size() + line.size() >= mMaxRecordBytes)
    {
        mAccepts = false;
        mByteLimitReached = true;
    }
    if (!mAccepts)
    {
        // Count the line without keeping its bytes.
        DropCause cause = DropCause::ByteLimit;
        if (!mByteLimitReached)
        {
            cause = mTargetStatus == ContinuationSpliceOutcome::MissingTarget ? DropCause::MissingTarget
                                                                              : DropCause::NotText;
        }
        Drop(cause, lineNumber);
        mPendingBlanks = 0;
        return false;
    }
    if (mKeepRawText)
    {
        // Blank lines stay in the raw text, but not in the target field.
        mRawText.append(mPendingBlanks, '\n');
        mRawText.push_back('\n');
        mRawText.append(line.data(), line.size());
    }
    mPendingBlanks = 0;
    mContinuation.push_back('\n');
    mContinuation.append(line.data(), line.size());
    mLastLine = lineNumber;
    return true;
}

ContinuationSpliceOutcome RecordAssembler::JoinContinuation(std::string &ownedBytes, std::string_view mmapBytes)
{
    if (mContinuation.empty())
    {
        return ContinuationSpliceOutcome::Ok;
    }
    return ExtendContinuationTarget(mValues, ownedBytes, mTarget, mContinuation, mmapBytes);
}

void RecordAssembler::Close(std::vector<CompactLogValue> &valuesOut)
{
    EndRun();
    valuesOut.clear();
    valuesOut.swap(mValues);
    mOpen = false;
    mHeaderWithoutTarget = false;
}

void RecordAssembler::Detach(State &state)
{
    state.open = mOpen;
    state.headerWithoutTarget = mHeaderWithoutTarget;
    state.target = mTarget;
    state.firstLine = mFirstLine;
    state.lastLine = mLastLine;
    state.pendingBlanks = mPendingBlanks;
    state.runCause = mRun.cause;
    state.runFirstLine = mRun.firstLine;
    state.runLastLine = mRun.lastLine;
    state.runLines = mRun.lines;
    state.values.clear();
    state.values.swap(mValues);
    state.continuation.clear();
    state.continuation.swap(mContinuation);

    mRun = Run{};
    mOpen = false;
    mHeaderWithoutTarget = false;
    mByteLimitReached = false;
    mStatusKnown = false;
    mPendingBlanks = 0;
    mRawText.clear();
}

void RecordAssembler::Adopt(State state, size_t lineOffset)
{
    assert(!mOpen && mRun.lines == 0);
    mOpen = state.open;
    mHeaderWithoutTarget = state.headerWithoutTarget;
    mByteLimitReached = false;
    mStatusKnown = false;
    mTarget = state.target;
    mFirstLine = state.firstLine + lineOffset;
    mLastLine = state.lastLine + lineOffset;
    mPendingBlanks = state.pendingBlanks;
    mRun = Run{};
    if (state.runLines != 0)
    {
        mRun = Run{
            .cause = state.runCause,
            .firstLine = state.runFirstLine + lineOffset,
            .lastLine = state.runLastLine + lineOffset,
            .lines = state.runLines,
        };
    }
    mValues = std::move(state.values);
    mContinuation = std::move(state.continuation);
    mRawText.clear();
}

} // namespace loglib::internal
