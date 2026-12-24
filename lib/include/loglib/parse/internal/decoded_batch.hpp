/**
 * @brief What the workers of the static pipeline produce for one batch of a mapped file.
 *
 * The pipeline cuts the file into line-aligned byte ranges, and a worker decodes each range into a DecodedBatch: the
 * rows, their errors and line offsets, and the facts the delivery stage needs to put the batches back in file order,
 * such as the lines before the first header and the record that is still open at the end. This header defines
 * these types and the function that cuts the file into ranges.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/core/row_batch.hpp"
#include "loglib/parse/internal/record_assembler.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace loglib::internal
{

/**
 * @brief What a worker produces for one batch. The delivery stage puts the batches back in file order before the sink
 * sees them.
 */
struct DecodedBatch
{
    uint64_t batchIndex = 0;
    /** @brief False for a part of a batch that more parts follow. The delivery stage sends rows on after whole batches.
     */
    bool endsBatch = true;
    /**
     * @brief The key ids of the time keys that the worker converts by name, as far as it has met them, sorted. The
     * delivery stage lists them as converted from this batch on.
     */
    std::vector<KeyId> automaticTimeKeys;
    std::vector<LogLine> lines;
    /** @brief The memory the fields of lines are taken from. The delivery stage gives it to the source before it passes
     * lines on.
     */
    FieldArena fields;
    std::vector<uint64_t> localLineOffsets;
    /**
     * @brief The errors of the batch, in line order, with the lines counted inside the batch. The delivery stage turns
     * them into absolute line numbers.
     */
    std::vector<ParseError> errors;
    /** @brief The keys this batch met first, in the order the decoder met them. The delivery stage announces them in
     * batch order.
     */
    std::vector<KeyId> firstSeenKeys;
    /**
     * @brief Staging area for the decoded strings of the batch. The delivery stage appends it to the file's arena and
     * shifts the offsets of the lines in one pass.
     */
    std::string ownedStringsArena;
    /**
     * @brief The indices in lines of the rows that may hold offsets into ownedStringsArena. Most rows hold none, so
     * the delivery stage shifts the offsets of these alone.
     */
    std::vector<size_t> rowsWithOwnedStrings;
    /**
     * @brief The number of source lines used by the batch: parsed lines, errors and skipped blank lines. It moves
     * the delivery stage's line counter on.
     */
    size_t totalLineCount = 0;
    /**
     * @brief A line before the first header of the batch, which the worker cannot judge because the record of the
     * previous batch may still be open.
     */
    struct LeadingEvent
    {
        enum class Kind : uint8_t
        {
            /** @brief A run of blank lines that starts at line. count says how many. */
            Blank,
            /** @brief A continuation line whose text is count bytes at offset in the file. */
            Continuation,
            /** @brief A line the decoder rejected, with its message. */
            Error,
            /** @brief A line the decoder skipped. */
            Skip,
        };
        Kind kind = Kind::Blank;
        /** @brief The line, counted inside the batch. */
        size_t line = 0;
        size_t count = 0;
        uint64_t offset = 0;
        std::string message;
    };
    /** @brief The lines before the first header, in order. The delivery stage replays them into its assembler. */
    std::vector<LeadingEvent> leadingEvents;
    /** @brief True when the batch holds a header. Without one, the record of the previous batch stays open. */
    bool hasHeader = false;
    /**
     * @brief The record that is open at the end of the batch, with its pending blank lines and the run of dropped
     * lines, counted inside the batch. Only valid when hasHeader is set. The delivery stage takes it over, seals the
     * record when a later header arrives, and seals it at the end of the file.
     */
    RecordAssembler::State openRecord;
    /**
     * @brief The strings of the open record. Its OwnedString values refer to this buffer and not to
     * ownedStringsArena, because the delivery stage moves that arena into the source.
     */
    std::string openRecordBytes;

    /**
     * @brief The line ranges of multi-line records that are complete inside this batch, counted inside the batch. The
     * delivery stage turns them into absolute line numbers.
     */
    std::vector<MultiLineRecordSpan> completedMultiLineSpans;
};

/** @brief One line-aligned slice of the mapped file handed from the pipeline to a worker: a batch or a part of one. */
struct ByteRange
{
    uint64_t batchIndex = 0;
    const char *bytesBegin = nullptr;
    const char *bytesEnd = nullptr;
    const char *fileEnd = nullptr;
    /** @brief True when the batch ends where the slice ends. */
    bool endsBatch = true;
};

/**
 * @brief Returns the function that cuts a mapped file into line-aligned batches, and the batches into parts.
 *
 * A batch has about batchSize bytes, extended to the end of its last line. Each call emits the next part of about
 * partSize bytes, extended the same way, but never past the end of its batch. The batches do not depend on partSize. A
 * null range yields no slices.
 */
inline auto MakeLineAlignedBatcher(const char *fileBegin, const char *fileEnd, size_t batchSize, size_t partSize)
{
    // The end of the line that holds the byte size bytes after from, but at most limit.
    const auto lineEndAfter = [](const char *from, size_t size, const char *limit) -> const char * {
        // Compared as sizes, because a pointer past the end of the file is undefined.
        if (std::cmp_greater_equal(size, limit - from))
        {
            return limit;
        }
        const char *target = from + size;
        const char *newline = static_cast<const char *>(memchr(target, '\n', static_cast<size_t>(limit - target)));
        return newline != nullptr ? newline + 1 : limit;
    };
    return [cursor = fileBegin,
            batchEnd = fileBegin,
            fileEnd,
            batchSize,
            partSize,
            lineEndAfter,
            batchIndex = uint64_t{0}](ByteRange &out) mutable -> bool {
        if (cursor == nullptr || cursor >= fileEnd)
        {
            return false;
        }
        if (cursor == batchEnd)
        {
            batchEnd = lineEndAfter(cursor, batchSize, fileEnd);
        }
        out.batchIndex = batchIndex++;
        out.bytesBegin = cursor;
        cursor = lineEndAfter(cursor, partSize, batchEnd);
        out.bytesEnd = cursor;
        out.fileEnd = fileEnd;
        out.endsBatch = cursor == batchEnd;
        return true;
    };
}

} // namespace loglib::internal
