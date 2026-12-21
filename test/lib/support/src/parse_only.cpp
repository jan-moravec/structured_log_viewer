#include <loglib_test/parse_only.hpp>

#include "loglib/core/internal/path_encoding.hpp"
#include "loglib/parse/format_detection.hpp"
#include "loglib/parse/parse.hpp"
#include "loglib/parse/parser_options.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace loglib;

namespace loglib_test
{

BufferingSink::BufferingSink(std::unique_ptr<FileLineSource> source)
    : mSource(std::move(source))
{
}

void BufferingSink::OnBatch(RowBatch batch)
{
    // Avoid reserve(size + n): some STL implementations take it as exact and make this quadratic. insert grows
    // geometrically.
    if (!batch.lines.empty())
    {
        mLines.insert(
            mLines.end(), std::make_move_iterator(batch.lines.begin()), std::make_move_iterator(batch.lines.end())
        );
    }
    if (!batch.localLineOffsets.empty())
    {
        mLineOffsets.insert(
            mLineOffsets.end(),
            std::make_move_iterator(batch.localLineOffsets.begin()),
            std::make_move_iterator(batch.localLineOffsets.end())
        );
    }
    if (!batch.multiLineSpans.empty())
    {
        mMultiLineSpans.insert(
            mMultiLineSpans.end(),
            std::make_move_iterator(batch.multiLineSpans.begin()),
            std::make_move_iterator(batch.multiLineSpans.end())
        );
    }
    if (!batch.errors.empty())
    {
        mErrors.insert(
            mErrors.end(), std::make_move_iterator(batch.errors.begin()), std::make_move_iterator(batch.errors.end())
        );
    }
}

void BufferingSink::OnFinished(bool /*cancelled*/)
{
    mFinished = true;
}

KeyIndex &BufferingSink::Keys()
{
    return mKeys;
}

LogData BufferingSink::TakeData()
{
    // Register spans after offsets so widened line lookups can resolve.
    if (mSource)
    {
        if (!mLineOffsets.empty())
        {
            mSource->AppendLineOffsets(mLineOffsets);
            mLineOffsets.clear();
        }
        if (!mMultiLineSpans.empty())
        {
            for (const auto &span : mMultiLineSpans)
            {
                mSource->RegisterMultiLineRecord(span.headerLineId, span.lastLineId);
            }
            mMultiLineSpans.clear();
        }
    }
    return {std::move(mSource), std::move(mLines), std::move(mKeys)};
}

std::vector<ParseError> BufferingSink::TakeErrors()
{
    return std::move(mErrors);
}

ParseResult ParseSource(
    const loglib::FormatSpec &format, std::unique_ptr<FileLineSource> fileSource, const ParserOptions &options
)
{
    // The sink owns the FileLineSource for the duration of the parse. TakeData moves it into the LogData, so the
    // back-pointers of the rows stay valid.
    FileLineSource *sourceRaw = fileSource.get();
    BufferingSink sink(std::move(fileSource));

    loglib::ParseFile(*sourceRaw, format, sink, options);

    LogData data = sink.TakeData();
    std::vector<ParseError> errors = sink.TakeErrors();
    return ParseResult{.data = std::move(data), .errors = std::move(errors)};
}

ParseResult ParsePath(const loglib::FormatSpec &format, const std::filesystem::path &path)
{
    return ParseSource(format, std::make_unique<FileLineSource>(path));
}

std::vector<std::string> SortedKeys(const KeyIndex &keys)
{
    std::vector<std::string> sorted;
    sorted.reserve(keys.Size());
    for (KeyId id = 0; id < keys.Size(); ++id)
    {
        sorted.emplace_back(keys.KeyOf(id));
    }
    std::ranges::sort(sorted);
    return sorted;
}

std::vector<std::string> SortedKeys(const LogData &data)
{
    return SortedKeys(data.Keys());
}

} // namespace loglib_test
