/**
 * @brief Turns the lines of a live stream into rows and batches.
 *
 * The streaming loop reads and cuts lines and runs the decoder, which depends on the format. Everything after the
 * decoder is the same for every format, and StreamRecordWriter does it once, in compiled code: it holds the record that
 * may still get continuation lines, reports lines that were dropped, stores a sealed record in the stream source,
 * converts its time columns and puts the row into the batch of the coalescer. The loop tells it about each line as an
 * event.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/stream_line_source.hpp"
#include "loglib/parse/internal/batch_coalescer.hpp"
#include "loglib/parse/internal/parse_runtime.hpp"
#include "loglib/parse/internal/record_assembler.hpp"
#include "loglib/parse/parser_options.hpp"
#include "loglib/time/internal/timestamp_promotion.hpp"

#include <chrono>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace loglib::internal
{

/**
 * @brief Turns the string values that appear in the stored raw line into slices of it.
 *
 * A stream row keeps its raw line, so a value that is a substring of that line need not be stored a second time. Each
 * such OwnedString field becomes a Slice field that the stream source resolves against the raw line. Values that
 * are not in the line, such as decoded escapes or text added from continuation lines, stay owned, and ownedArena is
 * rebuilt to hold only those.
 */
void SliceValuesOfRawLine(std::vector<CompactLogValue> &values, std::string &ownedArena, std::string_view rawLine);

/**
 * @brief The part of the streaming loop that does not depend on the decoder.
 *
 * It runs on the parser thread only. The record that is held back is committed when the next header comes, at the end
 * of the stream or when it has waited too long. Until then it can still change, so its raw text and its owned strings
 * are stored in the source only at that point.
 */
class StreamRecordWriter
{
public:
    /**
     * @brief Creates a writer that adds rows and errors to the pending batch of the coalescer.
     *
     * It sets up the time conversion from the options. declaredKeys are the keys interned before the run, which the
     * decoder never looks up.
     */
    StreamRecordWriter(
        StreamLineSource &source,
        KeyIndex &keys,
        const ParserOptions &options,
        BatchCoalescer &coalescer,
        std::span<const KeyId> declaredKeys
    );

    StreamRecordWriter(const StreamRecordWriter &) = delete;
    StreamRecordWriter &operator=(const StreamRecordWriter &) = delete;
    StreamRecordWriter(StreamRecordWriter &&) = delete;
    StreamRecordWriter &operator=(StreamRecordWriter &&) = delete;
    ~StreamRecordWriter() = default;

    /** @brief The cache of keys that the decoder looks up. The writer announces the keys that it meets. */
    [[nodiscard]] WorkerKeyCache &KeyCache() noexcept
    {
        return mScratch.keyCache;
    }

    /** @brief A blank line. It joins the open record only if a continuation line follows. */
    void AddBlank();

    /** @brief A line that the decoder could not read. message is what the decoder reported. */
    void AddDecodeError(size_t lineNumber, const std::string &message);

    /** @brief A line that the decoder skipped. */
    void AddSkippedLine();

    /** @brief A continuation line, which joins the open record or is dropped. */
    void AddContinuation(std::string_view line, size_t lineNumber);

    /**
     * @brief A header line. It seals the open record and opens a new one.
     *
     * rawLine is the text to store for the row. values and ownedBytes are what the decoder produced, and the writer
     * takes them. target is the field that continuation lines extend.
     */
    void AddHeader(
        std::string_view rawLine,
        std::vector<CompactLogValue> &values,
        std::string &ownedBytes,
        size_t lineNumber,
        KeyId target
    );

    /** @brief A line that was longer than the limit and was dropped. */
    void AddOversizedLine(size_t lineNumber);

    /** @brief Seals the open record if it has been open for at least maxAge. */
    void PublishIfOlderThan(std::chrono::milliseconds maxAge);

    /** @brief Seals the open record and ends the run of dropped lines. Call it at the end of the stream. */
    void Finish();

    /** @brief Tells the coalescer about the keys that the decoder met since the last call. Call it before each flush.
     */
    void AnnounceSeenKeys();

private:
    /** Stores the open record as a row of the pending batch. */
    void CommitPending();
    /** Reports the run of orphaned continuation lines, if there is one. */
    void FlushOrphanRun();
    /** Reads the clock, or uses the reference time of the options when there is one. */
    [[nodiscard]] std::chrono::system_clock::time_point ReadClock() const;

    StreamLineSource &mSource;
    const ParserOptions &mOptions;
    BatchCoalescer &mCoalescer;
    TimeConversion mTimeConversion;
    WorkerScratch mScratch;
    /** How many automatic time keys the coalescer was told about. */
    size_t mAnnouncedTimeKeys = 0;
    RecordAssembler mAssembler;
    std::string mRecordRawText;
    std::string mRecordOwnedBytes;
    std::chrono::steady_clock::time_point mRecordOpenedAt;
    size_t mOrphanRunFirstLine = 0;
    size_t mOrphanRunLastLine = 0;
};

} // namespace loglib::internal
