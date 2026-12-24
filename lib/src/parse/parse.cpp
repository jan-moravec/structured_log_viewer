#include "loglib/parse/parse.hpp"

#include "loglib/core/bytes_producer.hpp"
#include "loglib/core/diagnostic_fields.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/internal/path_encoding.hpp"
#include "loglib/core/stop_token.hpp"
#include "loglib/core/stream_line_source.hpp"
#include "loglib/parse/format_detection.hpp"
#include "loglib/parse/internal/format_parsers.hpp"
#include "loglib/parse/internal/static_parser_pipeline.hpp"
#include "loglib/parse/parse_sink.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib
{

/**
 * Gives a format its name in a log field. It is a member of loglib and not of the anonymous namespace, because jspdlog
 * finds it by argument-dependent lookup.
 */
// NOLINTNEXTLINE(misc-use-anonymous-namespace,readability-identifier-naming)
static std::string_view format_as(LogFormat format) noexcept
{
    switch (format)
    {
    case LogFormat::Json:
        return "json";
    case LogFormat::Logfmt:
        return "logfmt";
    case LogFormat::Csv:
        return "csv";
    case LogFormat::Regex:
        return "regex";
    }
    return "unknown";
}

namespace
{

/** Passes a parse on to the caller's sink and counts what goes by, for the line that ends the parse. */
class CountingSink final : public ParseSink
{
public:
    explicit CountingSink(ParseSink &inner) noexcept
        : mInner(inner)
    {
    }

    KeyIndex &Keys() override
    {
        return mInner.Keys();
    }

    void OnBatch(RowBatch batch) override
    {
        mRows += batch.lines.size();
        mErrors += batch.errors.size();
        mInner.OnBatch(std::move(batch));
    }

    void OnFinished(bool cancelled) override
    {
        mCancelled = cancelled;
        mInner.OnFinished(cancelled);
    }

    [[nodiscard]] std::uint64_t Rows() const noexcept
    {
        return mRows;
    }

    [[nodiscard]] std::uint64_t Errors() const noexcept
    {
        return mErrors;
    }

    [[nodiscard]] bool Cancelled() const noexcept
    {
        return mCancelled;
    }

private:
    ParseSink &mInner; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)
    std::uint64_t mRows = 0;
    std::uint64_t mErrors = 0;
    bool mCancelled = false;
};

void RunFileParser(FileLineSource &source, const FormatSpec &format, ParseSink &sink, const ParserOptions &options)
{
    switch (format.format)
    {
    case LogFormat::Json:
        internal::ParseJsonFile(source, sink, options);
        return;
    case LogFormat::Logfmt:
        internal::ParseLogfmtFile(source, sink, options, format.continuation);
        return;
    case LogFormat::Csv:
        internal::ParseCsvFile(source, sink, options);
        return;
    case LogFormat::Regex:
        internal::ParseRegexFile(source, sink, options, format.regex, format.continuation);
        return;
    }
    internal::ParseJsonFile(source, sink, options);
}

void RunStreamParser(
    BytesProducer &producer,
    StreamLineSource &source,
    const FormatSpec &format,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead
)
{
    switch (format.format)
    {
    case LogFormat::Json:
        internal::ParseJsonStream(producer, source, sink, options, std::move(readAhead));
        return;
    case LogFormat::Logfmt:
        internal::ParseLogfmtStream(producer, source, sink, options, std::move(readAhead), format.continuation);
        return;
    case LogFormat::Csv:
        internal::ParseCsvStream(producer, source, sink, options, std::move(readAhead));
        return;
    case LogFormat::Regex:
        internal::ParseRegexStream(
            producer, source, sink, options, std::move(readAhead), format.regex, format.continuation
        );
        return;
    }
    internal::ParseJsonStream(producer, source, sink, options, std::move(readAhead));
}

/**
 * The size of one peek chunk. It is small enough to keep the memory footprint tight while the probe budget drains, and
 * large enough that the system call overhead vanishes next to WaitForBytes.
 */
constexpr std::size_t PEEK_CHUNK_BYTES = 4096;

/**
 * How long the peek loop parks in WaitForBytes between Read calls that brought nothing. It matches
 * STREAMING_BATCH_FLUSH_INTERVAL of the streaming loop, so the adapter looks like a normal parser in profile traces.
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
    // The deadline starts with the first byte and not with the peek. A network listener is typically started well
    // before its senders connect, and an idle listener carries no format evidence. Until data arrives, wait for stop or
    // close only.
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
            // Early exit: DetectFormat returns a value only when a probe actually claimed the buffer. Once it commits,
            // reading more bytes cannot reverse the verdict, so hand off to the resolved parser without waiting for the
            // peek to fill or the deadline to elapse. Require at least one newline, so that detection does not run on a
            // partial first line that JSON or logfmt would rightly reject.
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
            // Clamp WaitForBytes to what is left of the deadline, so that it does not overshoot by up to
            // PEEK_WAIT_INTERVAL. duration_cast truncates toward zero, so break out and do not park for a zero
            // duration.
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

void ParseFile(FileLineSource &source, const FormatSpec &format, ParseSink &sink, const ParserOptions &options)
{
    const auto log = options.logger.with({field::INPUT, internal::PathToUtf8(source.Path())});
    log.debug(
        {field::FORMAT,
         format.format,
         field::THREADS,
         internal::ResolvePipelineSettings(options, source.StableBytes().size()).effectiveThreads,
         field::BYTES,
         source.StableBytes().size()},
        "file parse started"
    );
    const auto started = std::chrono::steady_clock::now();

    CountingSink counted(sink);
    RunFileParser(source, format, counted, options);

    log.info(
        {field::ROWS,
         counted.Rows(),
         field::ERRORS,
         counted.Errors(),
         field::ELAPSED_MS,
         std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started),
         field::CANCELLED,
         counted.Cancelled()},
        "file parse finished"
    );
}

void ParseStream(
    BytesProducer &producer,
    StreamLineSource &source,
    const FormatSpec &format,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead
)
{
    const auto log = options.logger.with({field::INPUT, producer.DisplayName()});
    log.info({field::FORMAT, format.format}, "stream parse started");
    const auto started = std::chrono::steady_clock::now();

    CountingSink counted(sink);
    RunStreamParser(producer, source, format, counted, options, std::move(readAhead));

    log.info(
        {field::ROWS,
         counted.Rows(),
         field::ERRORS,
         counted.Errors(),
         field::ELAPSED_MS,
         std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started),
         field::CANCELLED,
         counted.Cancelled()},
        "stream parse finished"
    );
}

FormatSpec DetectAndParseStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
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
    const std::optional<FormatSpec> found = sample.empty() ? std::nullopt : DetectFormat(sample, detection.templates);
    FormatSpec detected = found.value_or(FormatSpec{});
    const auto log = options.logger.with({field::INPUT, producer.DisplayName()});
    if (found.has_value())
    {
        log.debug({field::FORMAT, detected.format, field::BYTES, sample.size()}, "stream format detected");
    }
    else
    {
        log.info({field::BYTES, sample.size()}, "stream format not detected, parsing as JSON");
    }
    if (detection.onDetected)
    {
        detection.onDetected(detected);
    }
    ParseStream(producer, source, detected, sink, options, std::move(sample));
    return detected;
}

} // namespace loglib
