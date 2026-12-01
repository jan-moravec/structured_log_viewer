#include "loglib/parse/parse.hpp"

#include "loglib/core/bytes_producer.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/stop_token.hpp"
#include "loglib/core/stream_line_source.hpp"
#include "loglib/parse/format_detection.hpp"
#include "loglib/parse/internal/format_parsers.hpp"
#include "loglib/parse/parse_sink.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib
{

namespace
{

/**
 * Peek chunk size. Small enough to keep memory footprint tight
 * while draining the probe budget; large enough that the syscall
 * overhead vanishes next to WaitForBytes.
 */
constexpr std::size_t PEEK_CHUNK_BYTES = 4096;

/**
 * How long the peek loop parks in WaitForBytes between
 * non-productive Read calls. Matches the streaming loop's
 * STREAMING_BATCH_FLUSH_INTERVAL so the adapter is
 * indistinguishable from a normal parser in profile traces.
 */
constexpr auto PEEK_WAIT_INTERVAL = std::chrono::milliseconds(100);

std::string DrainPeek(
    BytesProducer &producer,
    std::size_t peekBudget,
    std::chrono::milliseconds peekTimeout,
    const StopToken &stopToken,
    const RegexTemplateCatalog &catalog
)
{
    std::string peek;
    peek.reserve(peekBudget);
    std::vector<char> chunk(PEEK_CHUNK_BYTES);
    const bool enforceDeadline = peekTimeout > std::chrono::milliseconds::zero();
    // The deadline starts with the first byte, not with the peek:
    // a network listener is typically started well before its
    // senders connect, and an idle listener carries no format
    // evidence. Until data arrives, wait for stop or close only.
    std::optional<std::chrono::steady_clock::time_point> deadline;
    while (peek.size() < peekBudget && !stopToken.StopRequested())
    {
        const std::size_t want = std::min(chunk.size(), peekBudget - peek.size());
        const std::size_t got = producer.Read(std::span<char>(chunk.data(), want));
        if (got != 0)
        {
            if (!deadline)
            {
                deadline = std::chrono::steady_clock::now() + peekTimeout;
            }
            peek.append(chunk.data(), got);
            // Early exit: DetectFormat only returns a
            // value when a probe actually claimed the buffer. Once
            // it commits, reading further bytes cannot reverse the
            // verdict, so hand off to the resolved parser without
            // waiting for the peek to fill or the deadline to
            // elapse. Gate on "there is at least one newline" so
            // we don't run detection on partial first lines that
            // JSON/logfmt would rightly reject.
            if (peek.contains('\n') && DetectFormat(peek, catalog).has_value())
            {
                break;
            }
            continue;
        }
        if (producer.IsClosed())
        {
            break;
        }
        if (enforceDeadline && deadline)
        {
            const auto now = std::chrono::steady_clock::now();
            if (now >= *deadline)
            {
                break;
            }
            // Clamp WaitForBytes at whatever's left of the
            // deadline so we don't overshoot by up to
            // PEEK_WAIT_INTERVAL. duration_cast truncates
            // toward zero; guard against a zero-duration park
            // by breaking out instead.
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(*deadline - now);
            const auto waitFor = std::min(remaining, PEEK_WAIT_INTERVAL);
            if (waitFor <= std::chrono::milliseconds::zero())
            {
                break;
            }
            producer.WaitForBytes(waitFor);
            continue;
        }
        producer.WaitForBytes(PEEK_WAIT_INTERVAL);
    }
    return peek;
}

} // namespace

void ParseFile(FileLineSource &source, const FormatSpec &format, ParseSink &sink, ParserOptions options)
{
    switch (format.format)
    {
    case LogFormat::Json:
        internal::ParseJsonFile(source, sink, std::move(options));
        return;
    case LogFormat::Logfmt:
        internal::ParseLogfmtFile(source, sink, std::move(options), format.logfmtMultiline);
        return;
    case LogFormat::Csv:
        internal::ParseCsvFile(source, sink, std::move(options));
        return;
    case LogFormat::Regex:
        internal::ParseRegexFile(source, sink, std::move(options), format.regex);
        return;
    }
    internal::ParseJsonFile(source, sink, std::move(options));
}

void ParseStream(
    BytesProducer &producer,
    StreamLineSource &source,
    const FormatSpec &format,
    ParseSink &sink,
    ParserOptions options,
    std::string readAhead
)
{
    switch (format.format)
    {
    case LogFormat::Json:
        internal::ParseJsonStream(producer, source, sink, std::move(options), std::move(readAhead));
        return;
    case LogFormat::Logfmt:
        internal::ParseLogfmtStream(
            producer, source, sink, std::move(options), std::move(readAhead), format.logfmtMultiline
        );
        return;
    case LogFormat::Csv:
        internal::ParseCsvStream(producer, source, sink, std::move(options), std::move(readAhead));
        return;
    case LogFormat::Regex:
        internal::ParseRegexStream(producer, source, sink, std::move(options), std::move(readAhead), format.regex);
        return;
    }
    internal::ParseJsonStream(producer, source, sink, std::move(options), std::move(readAhead));
}

FormatSpec DetectAndParseStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    ParserOptions options,
    const StreamDetection &detection,
    std::string readAhead
)
{
    // The read-ahead the caller already took comes first, then the peek, so the detector sees the head bytes that the
    // parse will see.
    std::string sample = std::move(readAhead);
    sample.append(
        DrainPeek(producer, detection.peekBytes, detection.peekTimeout, options.stopToken, detection.templates)
    );

    // Stop, timeout or the end of the stream may leave no bytes to detect. JSON then runs, so the sink still gets its
    // usual calls.
    FormatSpec detected =
        sample.empty() ? FormatSpec{} : DetectFormat(sample, detection.templates).value_or(FormatSpec{});
    detected.logfmtMultiline = detection.logfmtMultiline;
    if (detection.onDetected)
    {
        detection.onDetected(detected);
    }
    ParseStream(producer, source, detected, sink, std::move(options), std::move(sample));
    return detected;
}

} // namespace loglib
