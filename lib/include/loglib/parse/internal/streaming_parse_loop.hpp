/**
 * @brief Line loop for parsing a live stream.
 *
 * The loop reads bytes from the producer and flushes batches to the sink on a timer. It is the live-stream counterpart
 * of the static pipeline. Only the read loop and the call to the decoder of the format are templates. StreamLineCutter
 * cuts the bytes into lines, and StreamRecordWriter folds continuation lines into records and builds the rows, so that
 * code is compiled once and not once per format.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/core/bytes_producer.hpp"
#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/stop_token.hpp"
#include "loglib/core/stream_line_source.hpp"
#include "loglib/parse/internal/batch_coalescer.hpp"
#include "loglib/parse/internal/line_decoder.hpp"
#include "loglib/parse/internal/stream_line_cutter.hpp"
#include "loglib/parse/internal/stream_record_writer.hpp"
#include "loglib/parse/parse_sink.hpp"
#include "loglib/parse/parser_options.hpp"

#include <chrono>
#include <cstddef>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace loglib::internal
{

/**
 * @brief When the streaming loop sends a batch on: after this many lines, or after this much time. They are smaller
 * than for the static pipeline, because a stream is tuned for delay and not for throughput.
 */
constexpr size_t STREAMING_BATCH_FLUSH_LINES = 250;
constexpr auto STREAMING_BATCH_FLUSH_INTERVAL = std::chrono::milliseconds(100);

/**
 * @brief How long a multi-line record may stay hidden while the loop waits for the next header or the end of the
 * stream.
 */
constexpr auto STREAMING_PENDING_RECORD_MAX_AGE = std::chrono::milliseconds(500);

/**
 * @brief The size of one read from the producer. It equals the read-back chunk of TailingBytesProducer and is small
 * enough for a read to return promptly.
 */
constexpr size_t STREAMING_READ_BUFFER_SIZE = 64 * 1024;

/**
 * @brief The body of RunStreamingParseLoop, after the sink was started. It may throw.
 *
 * nextLineNumber is the line counter. The caller reads it after a throw, to say how far the run got. declaredKeys are
 * the keys interned before the run, which the decoder never looks up. Only the read loop and the decoder call are here.
 * StreamLineCutter cuts the lines and StreamRecordWriter handles what each line means.
 */
template <LineDecoder Decoder>
void RunStreamingParseLoopBody(
    BytesProducer &producer,
    StreamLineSource &source,
    Decoder &decoder,
    ParseSink &sink,
    const ParserOptions &options,
    BatchCoalescer &coalescer,
    size_t &nextLineNumber,
    std::span<const KeyId> declaredKeys,
    std::string readAhead
)
{
    StreamRecordWriter writer(source, sink.Keys(), options, coalescer, declaredKeys);
    StreamLineCutter cutter(std::move(readAhead), options.maxLineBytes, StripsBom<Decoder>());
    const StopToken stopToken = options.stopToken;
    std::vector<char> readBuffer(STREAMING_READ_BUFFER_SIZE);

    // Reused per line; the open record takes them when the line starts a record.
    std::vector<CompactLogValue> compactValues;
    std::string ownedArena;
    std::string lineError;
    LineContext context{
        .keys = sink.Keys(),
        .keyCache = writer.KeyCache(),
        .ownedBytes = ownedArena,
        .stableBytes = std::span<const char>{},
        .bytesAfterLine = 0,
    };

    const auto handleLine = [&](const StreamLine &line) {
        const size_t lineNumber = nextLineNumber++;
        if (line.decodable.empty())
        {
            writer.AddBlank();
            return;
        }
        ownedArena.clear();
        switch (decoder.Decode(line.decodable, context, compactValues, lineError))
        {
        case LineDecodeResult::Error:
            writer.AddDecodeError(lineNumber, lineError);
            return;
        case LineDecodeResult::Skip:
            writer.AddSkippedLine();
            return;
        case LineDecodeResult::Continue:
            writer.AddContinuation(line.decodable, lineNumber);
            return;
        case LineDecodeResult::Emit:
            writer.AddHeader(line.text, compactValues, ownedArena, lineNumber, decoder.ContinuationTarget());
            return;
        }
        std::unreachable();
    };

    // Handles the complete lines that the cutter holds. Stopping skips the lines that are left.
    const auto handleCutLines = [&] {
        for (;;)
        {
            StreamLine line;
            switch (cutter.Next(line))
            {
            case CutStatus::Line:
                handleLine(line);
                if (stopToken.StopRequested())
                {
                    return;
                }
                break;
            case CutStatus::OversizedLine:
                writer.AddOversizedLine(nextLineNumber++);
                break;
            case CutStatus::NeedMoreBytes:
                return;
            }
        }
    };
    const auto flushDue = [&] {
        writer.AnnounceSeenKeys();
        coalescer.FlushIfDue(nextLineNumber - 1);
    };

    // If the producer or the sink fails, the record that is still open holds valid lines. Send it before the failure is
    // reported, so that those lines are not lost.
    try
    {
        // Lines already present in the bytes that an earlier stage read come before anything the producer delivers.
        if (cutter.HasBytes() && !stopToken.StopRequested())
        {
            handleCutLines();
            flushDue();
        }

        bool reachedEnd = false;
        while (!reachedEnd && !stopToken.StopRequested())
        {
            const size_t read = producer.Read(std::span<char>(readBuffer.data(), readBuffer.size()));
            if (read != 0)
            {
                cutter.Append(readBuffer.data(), read);
                handleCutLines();
            }
            else if (producer.IsClosed())
            {
                reachedEnd = true;
                continue;
            }
            else
            {
                // Bound how long a quiet producer keeps a record invisible.
                writer.PublishIfOlderThan(STREAMING_PENDING_RECORD_MAX_AGE);
                flushDue();
                producer.WaitForBytes(STREAMING_BATCH_FLUSH_INTERVAL);
                continue;
            }
            flushDue();
        }

        StreamLine last;
        if (!stopToken.StopRequested() && cutter.TakeLast(last))
        {
            handleLine(last);
        }
    }
    catch (...)
    {
        try
        {
            writer.Finish();
            writer.AnnounceSeenKeys();
        }
        // NOLINTNEXTLINE(bugprone-empty-catch)
        catch (...)
        {
            // The original failure is the one to report.
        }
        throw;
    }

    // Flush the pending record before the terminal batch.
    writer.Finish();
    writer.AnnounceSeenKeys();
    coalescer.Finish(nextLineNumber - 1, stopToken.StopRequested());
}

/**
 * @brief Parses a live stream line by line for any format.
 *
 * The loop parses readAhead first, the bytes an earlier stage such as format detection already took from the producer,
 * and then reads from the producer. It hands each non-blank line to the decoder, which must satisfy LineDecoder. It
 * stores the raw text and the decoded strings in the source and puts the rows into batches, which are sent on after
 * STREAMING_BATCH_FLUSH_LINES lines or STREAMING_BATCH_FLUSH_INTERVAL.
 *
 * It runs on one thread, because a stream delivers thousands of lines per second and a thread pool would not pay off.
 * The source is changed on the parser thread and read by other threads at the same time, and the mutex and deque
 * storage of StreamLineSource make that safe.
 *
 * A Continue result adds the line to the raw text of the pending record and to the field that
 * decoder.ContinuationTarget names. A pending record is committed on Emit, at the end of the stream, or when it has
 * waited STREAMING_PENDING_RECORD_MAX_AGE.
 *
 * The loop announces the keys that decoders look up through the worker key cache, before each flush, and the
 * declaredKeys before the first row. A parser that interns its keys before calling, as the regex parser does for the
 * groups of its pattern, passes them as declaredKeys, so those columns appear even if no row has a value.
 *
 * When the loop throws, the sink still gets one last batch with an error that says so and the record that was still
 * open, and OnFinished, and the exception goes on to the caller. See BatchCoalescer::FinishAfterException.
 */
template <LineDecoder Decoder>
void RunStreamingParseLoop(
    BytesProducer &producer,
    StreamLineSource &source,
    Decoder &decoder,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead = {},
    std::span<const KeyId> declaredKeys = {}
)
{
    sink.OnStarted();

    BatchCoalescer coalescer(sink, sink.Keys(), STREAMING_BATCH_FLUSH_LINES, STREAMING_BATCH_FLUSH_INTERVAL);
    coalescer.AddSeenKeys(declaredKeys);
    size_t nextLineNumber = 1;

    try
    {
        RunStreamingParseLoopBody(
            producer, source, decoder, sink, options, coalescer, nextLineNumber, declaredKeys, std::move(readAhead)
        );
    }
    catch (...)
    {
        coalescer.FinishAfterException(nextLineNumber - 1, std::current_exception());
        throw;
    }
}

} // namespace loglib::internal
