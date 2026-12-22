/**
 * @brief Parses a whole file and returns the raw parser output, with no table in between.
 *
 * Parser unit tests need to see what a parser produces: its rows, keys and errors, before a table decides column types.
 * Through a table a key named timestamp becomes a time column and its values change type, which would hide what the
 * parser did. ParseSource and ParsePath parse in a given format with default options and collect everything into a
 * LogData. ParseText does the same for a string. Tests that need a table use LoadFile instead.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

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

/** @brief Parses text in the given format, as ParseSource does for a source over that text. */
[[nodiscard]] ParseResult ParseText(
    const loglib::FormatSpec &format, std::string text, const loglib::ParserOptions &options = {}
);

/** @brief Parses a file on disk in the given format, as ParseSource does for a source. */
[[nodiscard]] ParseResult ParsePath(const loglib::FormatSpec &format, const std::filesystem::path &path);

/** @brief The keys of an index in sorted order. */
[[nodiscard]] std::vector<std::string> SortedKeys(const loglib::KeyIndex &keys);

/** @brief The keys of a parsed log in sorted order. */
[[nodiscard]] std::vector<std::string> SortedKeys(const loglib::LogData &data);

} // namespace loglib_test
