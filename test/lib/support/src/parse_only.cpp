#include <loglib_test/parse_only.hpp>
#include <loglib_test/sources.hpp>

#include "loglib/parse/parse.hpp"
#include "loglib/parse/parser_options.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace loglib;

namespace loglib_test
{

namespace
{

/** Collects every batch of one parse into a single LogData. Use one sink for each parse. */
class BufferingSink : public ParseSink
{
public:
    /** Takes ownership of the source. The line offsets arrive with the batches and are applied by TakeData. */
    explicit BufferingSink(std::unique_ptr<FileLineSource> source)
        : mSource(std::move(source))
    {
    }

    KeyIndex &Keys() override
    {
        return mKeys;
    }

    void OnBatch(RowBatch batch) override;

    void OnFinished(bool /*cancelled*/) override
    {
    }

    /** Returns the collected data. Call it once, after the parse returns. */
    LogData TakeData();

    std::vector<ParseError> TakeErrors()
    {
        return std::move(mErrors);
    }

private:
    std::unique_ptr<FileLineSource> mSource;
    KeyIndex mKeys;
    std::vector<LogLine> mLines;
    std::vector<std::uint64_t> mLineOffsets;
    std::vector<MultiLineRecordSpan> mMultiLineSpans;
    std::vector<ParseError> mErrors;
};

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

} // namespace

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

ParseResult ParseText(const loglib::FormatSpec &format, std::string text, const ParserOptions &options)
{
    return ParseSource(format, MemorySource(std::move(text)), options);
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
