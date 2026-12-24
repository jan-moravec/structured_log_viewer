#include "loglib/core/log_data.hpp"

#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/stream_line_source.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace loglib
{

namespace
{

/**
 * The capacity to give the rows when a batch of a file does not fit, so that they rarely move again while the file
 * loads.
 *
 * It assumes that the rest of the file has as many rows per byte as the batch. One batch can be a bad sample, so the
 * capacity grows at most by MAX_GROWTH, and always enough for the cost of moving rows to stay linear.
 */
size_t RowCapacityFor(size_t capacity, size_t rowsNeeded, size_t batchRows, uint64_t batchBytes, uint64_t bytesLeft)
{
    constexpr double SPARE_ROOM = 1.05;
    constexpr size_t MIN_GROWTH = 2;
    constexpr size_t MAX_GROWTH = 8;
    const double rowsLeft = batchBytes == 0 ? 0.0
                                            : static_cast<double>(batchRows) * static_cast<double>(bytesLeft) /
                                                  static_cast<double>(batchBytes);
    const double expected = (static_cast<double>(rowsNeeded) + rowsLeft) * SPARE_ROOM;
    const size_t most = MAX_GROWTH * rowsNeeded;
    const size_t estimate = expected < static_cast<double>(most) ? static_cast<size_t>(expected) : most;
    return std::max({estimate, rowsNeeded, MIN_GROWTH * capacity});
}

} // namespace

LogData::LogData()
    : mEnumDictionaries(std::make_unique<EnumDictionaryRegistry>())
{
}

LogData::LogData(std::unique_ptr<LineSource> source, std::vector<LogLine> lines, KeyIndex keys)
    : mEnumDictionaries(std::make_unique<EnumDictionaryRegistry>()), mLines(std::move(lines)), mKeys(std::move(keys))
{
    if (source != nullptr)
    {
        AddSource(std::move(source));
    }
}

LineSource &LogData::AddSource(std::unique_ptr<LineSource> source)
{
    assert(source != nullptr);
    source->SetEnumDictionaries(mEnumDictionaries.get());
    if (auto *file = dynamic_cast<FileLineSource *>(source.get()); file != nullptr)
    {
        mFileBeingFilled = file;
    }
    else if (auto *stream = dynamic_cast<StreamLineSource *>(source.get()); stream != nullptr)
    {
        mStreamSources.push_back(stream);
    }
    mSources.push_back(std::move(source));
    return *mSources.back();
}

const std::vector<std::unique_ptr<LineSource>> &LogData::Sources() const noexcept
{
    return mSources;
}

const std::vector<StreamLineSource *> &LogData::StreamSources() const noexcept
{
    return mStreamSources;
}

void LogData::EvictPrefix(size_t count)
{
    count = std::min(count, mLines.size() - mHead);
    for (size_t row = mHead; row < mHead + count; ++row)
    {
        mLines[row].ReleaseFields();
    }
    mHead += count;
    // Moving the live rows costs as much as they are many, so wait until the dead rows are as many as the live ones.
    if (mHead != 0 && mHead >= mLines.size() - mHead)
    {
        mLines.erase(mLines.begin(), mLines.begin() + static_cast<std::ptrdiff_t>(mHead));
        mHead = 0;
    }
}

const KeyIndex &LogData::Keys() const
{
    return mKeys;
}

KeyIndex &LogData::Keys()
{
    return mKeys;
}

void LogData::AppendBatch(
    std::vector<LogLine> lines,
    const std::vector<uint64_t> &lineOffsets,
    std::span<const MultiLineRecordSpan> multiLineSpans
)
{
    const size_t rowsNeeded = mLines.size() + lines.size();
    if (rowsNeeded > mLines.capacity() && mFileBeingFilled != nullptr && !lineOffsets.empty())
    {
        const uint64_t batchBegin = mFileBeingFilled->EndOfLastLine();
        const uint64_t batchEnd = std::max(batchBegin, lineOffsets.back());
        const uint64_t fileEnd = std::max<uint64_t>(batchEnd, mFileBeingFilled->StableBytes().size());
        mLines.reserve(
            RowCapacityFor(mLines.capacity(), rowsNeeded, lines.size(), batchEnd - batchBegin, fileEnd - batchEnd)
        );
    }
    mLines.insert(mLines.end(), std::make_move_iterator(lines.begin()), std::make_move_iterator(lines.end()));

    if (!lineOffsets.empty() || !multiLineSpans.empty())
    {
        // File batches belong to the most recently added file source.
        FileLineSource *fileSource = mFileBeingFilled;
        assert(fileSource != nullptr);
        if (fileSource != nullptr)
        {
            if (!lineOffsets.empty())
            {
                fileSource->AppendLineOffsets(lineOffsets);
            }
            // Spans depend on offsets from the same batch.
            for (const auto &span : multiLineSpans)
            {
                fileSource->RegisterMultiLineRecord(span.headerLineId, span.lastLineId);
            }
        }
    }
}

} // namespace loglib
