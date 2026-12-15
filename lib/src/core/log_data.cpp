#include "loglib/core/log_data.hpp"

#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/stream_line_source.hpp"

#include <algorithm>
#include <cassert>
#include <utility>
#include <vector>

namespace loglib
{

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
    // There is no reserve per batch, because geometric growth of push_back is enough. Some standard libraries treat
    // reserve(size + n) as an exact request, which is quadratic.
    if (!lines.empty())
    {
        for (auto &line : lines)
        {
            mLines.push_back(std::move(line));
        }
    }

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

void LogData::ReserveLineOffsets(size_t count)
{
    if (mFileBeingFilled != nullptr && count != 0)
    {
        mFileBeingFilled->ReserveLineOffsets(count);
    }
}

} // namespace loglib
