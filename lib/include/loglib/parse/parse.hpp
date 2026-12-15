/**
 * @brief The entry points that parse a file or a live stream in a given format.
 *
 * A parse takes its format as a FormatSpec value: the LogFormat and the settings that apply to it. ParseFile reads a
 * whole FileLineSource through the parallel static pipeline, ParseStream reads a live stream from a BytesProducer on
 * the calling thread, and DetectAndParseStream works out the format from the first bytes of a stream before it parses.
 * All three send their rows to a ParseSink; ParseIntoTable in input/table_loader.hpp wraps them for the common case of
 * filling a LogTable, and DetectFormat in parse/format_detection.hpp picks the spec of a file.
 *
 * The set of formats is closed by design. Users add formats as regex templates. A new built-in format means a new line
 * decoder, detection rule and LogFormat value in the library.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/config/format_spec.hpp"
#include "loglib/parse/format_detection.hpp"
#include "loglib/parse/parser_options.hpp"
#include "loglib/parse/regex_template_catalog.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <string>

namespace loglib
{

class BytesProducer;
class FileLineSource;
class ParseSink;
class StreamLineSource;

/**
 * @brief The default time DetectAndParseStream reads the first bytes for. The clock starts when the first byte arrives,
 * so a source that has not sent anything yet does not use it up. It is the same as the timeout of PeekStdin.
 */
inline constexpr std::chrono::milliseconds DEFAULT_PEEK_TIMEOUT{500};

/**
 * @brief Parses a whole file in the given format and sends the rows to the sink.
 *
 * Rows refer to source, and their line ids are zero-based line numbers of the file. A regex spec with an empty or
 * invalid pattern sends one error and finishes the sink.
 */
void ParseFile(FileLineSource &source, const FormatSpec &format, ParseSink &sink, const ParserOptions &options = {});

/**
 * @brief Parses a live stream in the given format until it ends or options.stopToken fires.
 *
 * The readAhead bytes, which an earlier step such as format detection already took from the producer, are parsed
 * before anything the producer delivers. Rows refer to source, and their line ids are the ones AppendLine assigned,
 * starting at 1. The caller owns the producer and keeps it alive until this returns; another thread may stop it.
 */
void ParseStream(
    BytesProducer &producer,
    StreamLineSource &source,
    const FormatSpec &format,
    ParseSink &sink,
    const ParserOptions &options = {},
    std::string readAhead = {}
);

/** @brief How DetectAndParseStream finds the format. */
struct StreamDetection
{
    /** @brief The regex templates detection tries. */
    RegexTemplateCatalog templates = RegexTemplateCatalog::Builtin();

    /** @brief How many bytes to read for detection. Reading stops earlier once the bytes are enough to decide. */
    std::size_t peekBytes = PROBE_BYTES_BUDGET;

    /** @brief The time limit for reading, counted from the first byte. Zero or less turns it off. */
    std::chrono::milliseconds peekTimeout = DEFAULT_PEEK_TIMEOUT;

    /**
     * @brief Called once on the parsing thread with the chosen format, before the parse starts. The caller may change
     * the format, for example to turn off logfmt continuation lines, and the parse uses what it leaves. It may also
     * record the format while the stream is still running. May be empty.
     */
    std::function<void(FormatSpec &)> onDetected;
};

/**
 * @brief Reads the first bytes of the stream, detects the format, then parses as ParseStream does. Returns the format
 * used.
 *
 * The readAhead bytes and up to detection.peekBytes bytes from the producer form the sample, and the parse starts with
 * all of them, so no byte is lost or read twice. Reading follows the producer's WaitForBytes and stops when
 * options.stopToken fires; it waits for the first byte without a time limit. When nothing matches, or the stream ends
 * or stops before any byte arrives, the stream is parsed as JSON. The returned format is the one that was parsed, as
 * detection.onDetected left it.
 */
FormatSpec DetectAndParseStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    const ParserOptions &options = {},
    const StreamDetection &detection = {},
    std::string readAhead = {}
);

} // namespace loglib
