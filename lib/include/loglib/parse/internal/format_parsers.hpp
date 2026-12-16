/**
 * @brief The parse functions of each built-in format, which ParseFile and ParseStream dispatch to, and the checks that
 * detection uses.
 *
 * Each format has one line decoder and two short functions that run it: one over a whole file through the static
 * pipeline, and one over a live stream through the streaming loop. ParseFile and ParseStream in parse/parse.hpp pick
 * the pair that matches the LogFormat of a FormatSpec with a switch, so a parse makes no virtual call. The set of
 * formats is closed; a new built-in format adds its decoder, its two functions here and a LogFormat value. A format
 * that can be recognized from its content also declares a LooksLike check here, which DetectFormat and SampleFitsFormat
 * call.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/config/format_spec.hpp"
#include "loglib/parse/parser_options.hpp"

#include <string>
#include <string_view>

namespace loglib
{

class BytesProducer;
class FileLineSource;
class ParseSink;
class StreamLineSource;

namespace internal
{

/** @brief True if the first non-blank line of the sample is a JSON object. */
[[nodiscard]] bool LooksLikeJson(std::string_view sample);

/** @brief True if the first non-blank line of the sample looks like key=value pairs. */
[[nodiscard]] bool LooksLikeLogfmt(std::string_view sample);

/** @brief True if the sample starts with a line that looks like a CSV header and has a second line with as many cells.
 */
[[nodiscard]] bool LooksLikeCsv(std::string_view sample);

void ParseJsonFile(FileLineSource &source, ParseSink &sink, const ParserOptions &options);
void ParseJsonStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead
);

/**
 * @brief With any continuation mode but None, a line that starts with a space or tab continues the last field of the
 * previous record. Logfmt has no header pattern, so UntilNextHeader acts as Indented.
 */
void ParseLogfmtFile(
    FileLineSource &source, ParseSink &sink, const ParserOptions &options, ContinuationMode continuation
);
void ParseLogfmtStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead,
    ContinuationMode continuation
);

/** @brief The first non-blank line is the header and names the columns; it produces no row. */
void ParseCsvFile(FileLineSource &source, ParseSink &sink, const ParserOptions &options);
void ParseCsvStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead
);

/**
 * @brief An empty or invalid pattern, a pattern without named groups or a header anchor that does not compile sends one
 * error to the sink and finishes it.
 */
void ParseRegexFile(
    FileLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    const RegexSettings &settings,
    ContinuationMode continuation
);
void ParseRegexStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead,
    const RegexSettings &settings,
    ContinuationMode continuation
);

} // namespace internal

} // namespace loglib
