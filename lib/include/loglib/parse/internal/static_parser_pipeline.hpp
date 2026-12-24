/**
 * @brief Parallel pipeline for parsing a memory-mapped file.
 *
 * The pipeline cuts the file into line-aligned batches, decodes them on worker threads with the line decoder of the
 * format, and then delivers the results in file order on a single thread before they reach the sink. A parser plugs in
 * only a LineDecoder and reuses the rest. Only the TBB filters and the workers are templates. FileBatchDelivery, the
 * delivery stage, is compiled once and not once per format.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/core/stop_token.hpp"
#include "loglib/parse/internal/batch_coalescer.hpp"
#include "loglib/parse/internal/batch_decode.hpp"
#include "loglib/parse/internal/decoded_batch.hpp"
#include "loglib/parse/internal/line_decoder.hpp"
#include "loglib/parse/internal/parse_runtime.hpp"
#include "loglib/parse/internal/record_assembler.hpp"
#include "loglib/parse/parse_sink.hpp"
#include "loglib/parse/parser_options.hpp"
#include "loglib/time/internal/timestamp_promotion.hpp"

#include <oneapi/tbb/enumerable_thread_specific.h>
#include <oneapi/tbb/parallel_pipeline.h>
#include <oneapi/tbb/task_arena.h>

#include <chrono>
#include <cstddef>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace loglib::internal
{

/** @brief When the static pipeline sends a batch on: after this many lines, or after this much time. */
inline constexpr size_t STATIC_BATCH_FLUSH_LINES = 1000;
inline constexpr auto STATIC_BATCH_FLUSH_INTERVAL = std::chrono::milliseconds(50);

/** @brief The number of threads and of parts in flight, and the size of a batch and of its parts, after defaults. */
struct ResolvedPipelineSettings
{
    unsigned int effectiveThreads = 1;
    size_t ntokens = 0;
    size_t batchBytes = 0;
    size_t partBytes = 0;
};

/**
 * @brief Applies the defaults to the options for a file of the given size.
 *
 * A file of a few megabytes has fewer batches than there are threads, so with the default batch size its batches are
 * decoded in several parts. The batches stay the same, because the table detects column types batch by batch. Otherwise
 * the types could depend on the number of threads.
 */
ResolvedPipelineSettings ResolvePipelineSettings(const ParserOptions &options, size_t fileBytes);

/**
 * @brief The delivery stage of the static pipeline: puts decoded batches back in file order and hands them to the
 * coalescer.
 *
 * It runs on one thread, once per batch and in file order. It moves the line ids of a batch to file positions and gives
 * the strings of the batch to the source. It also holds the one RecordAssembler of the file. A worker decodes the lines
 * of its batch from the first header on, and hands over the record that is still open. The lines before that header are
 * replayed here as events, so the open record of the previous batch takes them, or they are dropped, as the
 * continuation rules say. The record is sealed when the next header arrives or the file ends: its text is joined, its
 * strings go to the arena of the source, its time columns are converted and its row goes out before the rows of that
 * batch. Nothing here depends on the format, so one compiled copy serves every decoder.
 */
class FileBatchDelivery
{
public:
    /**
     * @brief Creates a delivery that numbers lines from nextLineNumber, which it advances with every batch.
     *
     * timeConversion converts the time columns of the sealed record, and must outlive the delivery. The record reads
     * time text without an offset in zone, and now is the reference time for formats without a year.
     */
    FileBatchDelivery(
        FileLineSource &source,
        BatchCoalescer &coalescer,
        size_t &nextLineNumber,
        const TimeConversion &timeConversion,
        const TimeZoneContext &zone,
        std::chrono::system_clock::time_point now
    );

    /** @brief Delivers the next batch in file order. */
    void Deliver(DecodedBatch parsed);

    /**
     * @brief Seals the open record into the pending batch and ends the open run of dropped lines, so that they are not
     * lost.
     *
     * Call it when the parse ends, or before an exception is reported, because the open record holds valid lines.
     */
    void FlushOpenRecord();

    /** @brief Flushes the open record, sends the last batch and finishes the sink. */
    void Finish(bool wasCancelled);

private:
    /** @brief Makes the open record into a row of the pending batch. Does nothing when no record is open. */
    void SealOpenRecord();
    /** @brief Hands the lines before the first header of a batch to the assembler. */
    void ReplayLeadingEvents(const DecodedBatch &parsed, size_t lineNumberDelta);
    /** @brief Teaches the scratch the time keys that the workers found by name. */
    void LearnAutomaticTimeKeys(std::span<const KeyId> keys);

    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    FileLineSource &mSource;
    BatchCoalescer &mCoalescer;
    size_t &mNextLineNumber;
    const TimeConversion &mTimeConversion;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
    RecordAssembler mAssembler;
    /** @brief The strings of the open record. Its OwnedString values refer to this buffer until the record is sealed.
     */
    std::string mOpenRecordBytes;
    /** @brief Converts the time columns of sealed records. It never interns keys. */
    WorkerScratch mScratch;
};

/**
 * @brief The body of RunStaticParserPipeline, after the sink was started. It may throw.
 *
 * nextLineNumber is the line counter. The caller reads it after a throw, to say how far the run got. declaredKeys are
 * the keys interned before the run, which the workers never meet. Only the TBB filters, the workers and the decoder
 * factory are here. FileBatchDelivery does the rest.
 */
template <LineDecoder Decoder, class MakeDecoder>
void RunStaticParserPipelineBody(
    FileLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    const MakeDecoder &makeDecoder,
    BatchCoalescer &coalescer,
    size_t &nextLineNumber,
    std::span<const KeyId> declaredKeys
)
{
    KeyIndex &keys = sink.Keys();

    const auto now = options.sourceTime.Now();
    const TimeConversion timeConversion = BuildTimeConversion(keys, options.columns, declaredKeys);
    const std::span<const TimeColumnSpec> timeSpecs(timeConversion.specs);

    coalescer.SetConvertedTimeKeys(ConvertedTimeKeys(timeSpecs));

    // Sink contract: at least one OnBatch before OnFinished on every early-exit path.
    if (options.stopToken.StopRequested())
    {
        coalescer.Finish(0, true);
        return;
    }

    if (source.StableBytes().empty())
    {
        coalescer.Finish(0, false);
        return;
    }

    const ResolvedPipelineSettings settings = ResolvePipelineSettings(options, source.StableBytes().size());
    // Guess of the average line length in bytes, used only to size the offsets table up front.
    constexpr size_t ASSUMED_BYTES_PER_LINE = 100;
    source.ReserveLineOffsets(source.StableBytes().size() / ASSUMED_BYTES_PER_LINE);

    // Each worker thread has its own scratch and its own decoder, which owns the scratch of its format.
    struct Worker
    {
        WorkerScratch scratch;
        Decoder decoder;
    };
    oneapi::tbb::enumerable_thread_specific<Worker> workers([&] {
        Worker worker{.scratch = {}, .decoder = makeDecoder()};
        worker.scratch.keyCache.autoTime.plan = &timeConversion.automatic;
        worker.scratch.zone = options.sourceTime.zone;
        worker.scratch.now = now;
        return worker;
    });
    FileBatchDelivery delivery(source, coalescer, nextLineNumber, timeConversion, options.sourceTime.zone, now);
    const StopToken stopToken = options.stopToken;

    // Cuts the file into line-aligned batches, in order. It stops cutting when the stop token fires.
    const std::span<const char> fileBytes = source.StableBytes();
    const char *fileBegin = fileBytes.data();
    auto nextPart = MakeLineAlignedBatcher(
        fileBegin,
        fileBegin != nullptr ? fileBegin + fileBytes.size() : nullptr,
        settings.batchBytes,
        settings.partBytes
    );
    auto cutBatches = [&](oneapi::tbb::flow_control &fc) -> ByteRange {
        ByteRange range{};
        if (stopToken.StopRequested() || !nextPart(range))
        {
            fc.stop();
            return ByteRange{};
        }
        return range;
    };

    // Decodes one batch on a worker thread. Every row gets its source and a line id counted inside the batch, and the
    // time columns are converted.
    auto decodeBatch = [&](ByteRange token) -> DecodedBatch {
        Worker &worker = workers.local();
        worker.scratch.EnsureTimeColumnCapacity(timeSpecs.size());

        worker.scratch.keyCache.BeginBatch();
        DecodedBatch parsed;
        DecodeBatch(token, worker.decoder, worker.scratch, keys, source, timeSpecs, parsed);
        parsed.firstSeenKeys = worker.scratch.keyCache.TakeFirstSeen();
        parsed.automaticTimeKeys = worker.scratch.keyCache.autoTime.keyIds;
        return parsed;
    };

    // The pipeline runs in its own arena, so its thread limit applies to this parse only. Other TBB users in the
    // process, such as a filter running for another tab, keep their own concurrency.
    oneapi::tbb::task_arena arena(static_cast<int>(settings.effectiveThreads));
    try
    {
        arena.execute([&] {
            oneapi::tbb::parallel_pipeline(
                settings.ntokens,
                oneapi::tbb::make_filter<void, ByteRange>(oneapi::tbb::filter_mode::serial_in_order, cutBatches) &
                    oneapi::tbb::make_filter<ByteRange, DecodedBatch>(oneapi::tbb::filter_mode::parallel, decodeBatch) &
                    oneapi::tbb::make_filter<DecodedBatch, void>(
                        oneapi::tbb::filter_mode::serial_in_order,
                        [&](DecodedBatch parsed) { delivery.Deliver(std::move(parsed)); }
                    )
            );
        });
    }
    catch (...)
    {
        // The open record holds the lines read so far and is a valid row. Send it before the failure is reported.
        delivery.FlushOpenRecord();
        throw;
    }

    delivery.Finish(stopToken.StopRequested());
}

/**
 * @brief Parses a memory-mapped file in parallel and sends the result to the sink in file order.
 *
 * - The cut stage runs in order and cuts the file into batches. It stops cutting when the stop token fires.
 * - The decode stage runs in parallel and decodes the batches with the line decoder that makeDecoder returns for each
 *   worker. It gives every row its source and a line id counted inside the batch, and converts the time columns.
 * - The delivery stage runs in order. It shifts the line ids to file positions, appends each batch's strings to the
 *   arena of the file, carries the open record across batch edges, coalesces batches, announces the new keys and calls
 *   the sink.
 *
 * The decode stage records the keys it meets first in each batch, and the delivery stage announces them in batch order,
 * so the new keys come in the order they first appear in the file, however the workers were scheduled. declaredKeys are
 * announced before the first row. A parser that interns its keys before the pipeline starts, such as CSV with its
 * header, passes them there so they appear even if no row has a value.
 *
 * When the parse throws, the sink still gets one last batch with an error that says so and the record that was still
 * open, and OnFinished, and the exception goes on to the caller. See BatchCoalescer::FinishAfterException. TBB cancels
 * the pipeline and rethrows a stage's exception on the calling thread, so the sink is never called from two threads at
 * once.
 */
template <LineDecoder Decoder, class MakeDecoder>
void RunStaticParserPipeline(
    FileLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    const MakeDecoder &makeDecoder,
    std::span<const KeyId> declaredKeys = {}
)
{
    BatchCoalescer coalescer(sink, sink.Keys(), STATIC_BATCH_FLUSH_LINES, STATIC_BATCH_FLUSH_INTERVAL);
    coalescer.AddSeenKeys(declaredKeys);
    size_t nextLineNumber = 1;

    try
    {
        RunStaticParserPipelineBody<Decoder>(
            source, sink, options, makeDecoder, coalescer, nextLineNumber, declaredKeys
        );
    }
    catch (...)
    {
        coalescer.FinishAfterException(nextLineNumber - 1, std::current_exception());
        throw;
    }
}

} // namespace loglib::internal
