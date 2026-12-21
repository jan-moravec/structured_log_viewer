/**
 * @brief Parses a whole file and returns the raw parser output, with no table in between.
 *
 * Parser unit tests need to see what a parser produces: its rows, keys and errors, before a table decides column types.
 * Through a table a key named timestamp becomes a time column and its values change type, which would hide what the
 * parser did. ParseFile parses a file in a given format with default options and collects everything into a LogData.
 * BufferingSink is the sink it uses, for tests that drive a parser themselves. Tests that need a table use LoadFile
 * instead.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib_test/common.hpp>

#include "loglib/core/file_line_source.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/log_data.hpp"
#include "loglib/parse/parse.hpp"
#include "loglib/parse/parse_sink.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace loglib_test
{

/** @brief Buffered output of a synchronous parse. */
struct ParseResult
{
    loglib::LogData data;
    std::vector<loglib::ParseError> errors;

    /** @brief The file the rows came from, or null when the parse had no file source. */
    [[nodiscard]] const loglib::FileLineSource *FileSource() const noexcept
    {
        return data.Sources().empty() ? nullptr
                                      : dynamic_cast<const loglib::FileLineSource *>(data.Sources().front().get());
    }
};

/**
 * @brief A sink that collects every batch of one parse into a single LogData. Use one sink for each parse.
 */
class BufferingSink : public loglib::ParseSink
{
public:
    /** @brief Takes ownership of the source. The line offsets arrive with the batches and are applied by TakeData. */
    explicit BufferingSink(std::unique_ptr<loglib::FileLineSource> source);

    loglib::KeyIndex &Keys() override;

    void OnBatch(loglib::RowBatch batch) override;
    void OnFinished(bool cancelled) override;

    /** @brief Returns the collected data. Call it once, after OnFinished. */
    loglib::LogData TakeData();
    /** @brief Returns the collected errors. */
    std::vector<loglib::ParseError> TakeErrors();

private:
    std::unique_ptr<loglib::FileLineSource> mSource;
    loglib::KeyIndex mKeys;
    std::vector<loglib::LogLine> mLines;
    std::vector<std::uint64_t> mLineOffsets;
    std::vector<loglib::MultiLineRecordSpan> mMultiLineSpans;
    std::vector<loglib::ParseError> mErrors;
    bool mFinished = false;
};

/**
 * @brief Parses a whole file in the given format and returns everything it found.
 *
 * Throws std::runtime_error if the file does not exist or is empty.
 */
[[nodiscard]] ParseResult ParseFile(const loglib::FormatSpec &format, const std::filesystem::path &file);

/**
 * @brief Parses a source in the given format and returns everything it found.
 *
 * The result keeps the source alive, so its rows stay valid. Use it with MemorySource for tests that only need the text
 * of a file. With the default options, the values of keys that are named like times become timestamps.
 */
[[nodiscard]] ParseResult ParseSource(
    const loglib::FormatSpec &format,
    std::unique_ptr<loglib::FileLineSource> source,
    const loglib::ParserOptions &options = {}
);

/**
 * @brief Detects the format of a file as LoadFile does and parses it in that format.
 *
 * Throws std::runtime_error if the file cannot be read, is empty, or no format matches it.
 */
[[nodiscard]] ParseResult ParseFile(const std::filesystem::path &file);

/** @brief The keys of an index in sorted order. */
[[nodiscard]] std::vector<std::string> SortedKeys(const loglib::KeyIndex &keys);

/** @brief The keys of a parsed log in sorted order. */
[[nodiscard]] std::vector<std::string> SortedKeys(const loglib::LogData &data);

} // namespace loglib_test
