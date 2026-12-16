/**
 * @brief The one place that knows how continuation lines join a record, and what happens to the ones that cannot.
 *
 * A record is one row that can span several physical lines: a header line decoded by a format, followed by indented or
 * unmatched lines that belong to one of its fields. Both drivers, the file pipeline and the live-stream loop, tell a
 * RecordAssembler about each line in input order, as an event: a header, a continuation, a blank, or a line that is
 * none of these. They do not look at how the input was cut. The assembler holds the open record, joins continuation
 * text into its target field and, for a continuation line that cannot be kept, reports the line as part of a run of
 * dropped lines. The rules are:
 *
 * - A header seals the open record and opens a new one. When the format names no target for continuation lines, the
 *   continuation lines after the header are dropped because the target is missing, not as orphans.
 * - A continuation line joins the target field of the open record. Blank lines between the record and a later
 *   continuation line join with it. Blank lines after the last continuation line are separators.
 * - A continuation line is dropped when no record is open, which makes it orphaned, or when the target field is not
 *   present in the record, is not text, or the record reached the byte limit.
 * - Dropped lines of the same cause, one after the other, form a run. Blank lines inside a run neither end it nor
 *   count in it. A header, a line with a decode error, a skipped line or an oversized line ends it, and so does the end
 *   of the input and sealing the record by a driver.
 * - Each run is one error, from its first to its last dropped line, pushed to the error list when the run ends. So the
 *   errors of one driver are in the order of their first line.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/row_batch.hpp"
#include "loglib/parse/internal/line_decoder.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace loglib::internal
{

/**
 * @brief The error for a run of count orphaned continuation lines that start at firstLine and end at lastLine.
 *
 * The span can be longer than the count, because blank lines inside the run are not counted.
 */
ParseError MakeOrphanedContinuationError(size_t firstLine, size_t lastLine, size_t count);

/**
 * @brief Adds continuation text, with a separator in front, to a field of a record.
 *
 * A value that lives in the mapped file needs mmapBytes and is first copied into ownedArena. A field that has no text
 * yet, such as a bare key=, gets the text without a separator.
 */
ContinuationSpliceOutcome ExtendContinuationTarget(
    std::vector<CompactLogValue> &values,
    std::string &ownedArena,
    KeyId targetKey,
    std::string_view continuationBytes,
    std::string_view mmapBytes = std::string_view{}
);

/**
 * @brief Tells whether continuation text can be added to a field, and why not when it cannot.
 *
 * A text field, a field with no value and a slice of the mapped file can take text. A missing field or a number cannot.
 */
ContinuationSpliceOutcome CheckContinuationTarget(std::span<const CompactLogValue> values, KeyId targetKey);

/**
 * @brief Why continuation lines were dropped. Lines in one run have the same cause.
 */
enum class DropCause : uint8_t
{
    /** @brief No record was open. */
    Orphaned,
    /** @brief The target field is not in the record. */
    MissingTarget,
    /** @brief The target field holds something other than text. */
    NotText,
    /** @brief The record reached the byte limit. */
    ByteLimit,
};

/**
 * @brief The record a driver holds open until the next header, the end of the input or its age limit seals it, and the
 * run of dropped continuation lines next to it.
 *
 * The driver owns the error list, which must outlive the assembler.
 */
class RecordAssembler
{
public:
    /**
     * @brief Creates an assembler that pushes the error of each finished run to errors.
     *
     * A record stops taking continuation text when it would reach maxRecordBytes, which a stream sets to its line limit
     * so that memory stays bounded. With keepRawText it also keeps the lines of the continuation, with the blank lines
     * between them, for a driver that stores the raw text of every row.
     */
    explicit RecordAssembler(
        std::vector<ParseError> &errors,
        size_t maxRecordBytes = std::numeric_limits<size_t>::max(),
        bool keepRawText = false
    ) noexcept;

    /**
     * @brief Opens a record and takes its values. It ends the run of dropped lines that was open. The assembler must be
     * closed.
     *
     * target is the field that continuation lines extend. When it cannot take text, the continuation lines are dropped
     * without keeping their bytes, so memory stays bounded.
     */
    void Open(std::vector<CompactLogValue> &values, size_t firstLine, KeyId target);

    /**
     * @brief Notes a header of a format that names no field for continuation lines, when the driver builds the row of
     * the header itself.
     *
     * No record stays open, but the continuation lines after it are dropped because the target is missing, not as
     * orphans. It ends the run of dropped lines that was open.
     */
    void NoteHeaderWithoutTarget();

    [[nodiscard]] bool IsOpen() const noexcept
    {
        return mOpen;
    }

    /** @brief The line where the record starts. */
    [[nodiscard]] size_t FirstLine() const noexcept
    {
        return mFirstLine;
    }

    /** @brief The last line that holds text of the record: the header, or the last continuation line that was kept. */
    [[nodiscard]] size_t LastLine() const noexcept
    {
        return mLastLine;
    }

    [[nodiscard]] KeyId Target() const noexcept
    {
        return mTarget;
    }

    /** @brief Notes a blank line after the record. It joins the record only if another continuation follows. */
    void AddBlank();

    /**
     * @brief Adds a continuation line to the open record, or drops it.
     *
     * Returns true when the line is kept. A dropped line extends the run of dropped lines, or starts a new one.
     */
    bool AddContinuation(std::string_view line, size_t lineNumber);

    /**
     * @brief Ends the run of dropped lines and pushes its error.
     *
     * Call it for a line that is neither a header, a continuation nor blank, before the line is handled, so that the
     * error of the run comes first. Call it at the end of the input too. It does nothing when no run is open.
     */
    void EndRun();

    /** @brief The text of the kept continuation lines, each with a newline in front. */
    [[nodiscard]] std::string_view ContinuationText() const noexcept
    {
        return mContinuation;
    }

    /** @brief The kept continuation lines as they stand in the input, with the blank lines between them. */
    [[nodiscard]] std::string_view RawContinuationText() const noexcept
    {
        return mRawText;
    }

    /** @brief The values of the open record. */
    [[nodiscard]] std::vector<CompactLogValue> &Values() noexcept
    {
        return mValues;
    }

    /**
     * @brief Joins the continuation text into the target field. Ok when there was none.
     *
     * ownedBytes receives the joined text. mmapBytes is the mapped file, needed when the field is a slice of it.
     */
    ContinuationSpliceOutcome JoinContinuation(std::string &ownedBytes, std::string_view mmapBytes);

    /**
     * @brief Closes the record and gives its values to the caller, who gets the old vector back to reuse.
     *
     * It ends the run of dropped lines, because a continuation line after this is orphaned and not dropped for the
     * cause of the run.
     */
    void Close(std::vector<CompactLogValue> &valuesOut);

    /**
     * @brief What an assembler holds between two lines: the open record with its continuation text and pending blank
     * lines, the run of dropped lines, and whether the last header named no target.
     *
     * A worker of the file pipeline hands it to the delivery stage at the end of its batch, so the record can go on in
     * the next batch. Line numbers are those of the assembler that gave it out. The byte limit and the raw text are
     * not part of it, because only a stream uses them.
     */
    struct State
    {
        bool open = false;
        bool headerWithoutTarget = false;
        KeyId target = INVALID_KEY_ID;
        size_t firstLine = 0;
        size_t lastLine = 0;
        size_t pendingBlanks = 0;
        /** @brief The run of dropped lines, empty when runLines is 0. */
        DropCause runCause = DropCause::Orphaned;
        size_t runFirstLine = 0;
        size_t runLastLine = 0;
        size_t runLines = 0;
        std::vector<CompactLogValue> values;
        std::string continuation;
    };

    /** @brief Moves everything the assembler holds into state and leaves the assembler closed, without a run. */
    void Detach(State &state);

    /**
     * @brief Takes over a state that another assembler gave out. Its line numbers get lineOffset added.
     *
     * The assembler must be closed and have no run, as after Close and EndRun.
     */
    void Adopt(State state, size_t lineOffset);

private:
    /** @brief The dropped lines of one cause that follow each other. */
    struct Run
    {
        DropCause cause = DropCause::Orphaned;
        size_t firstLine = 0;
        size_t lastLine = 0;
        size_t lines = 0;
    };

    /**
     * @brief Looks at the target field the first time it is needed, so a record without continuation lines never pays
     * for it.
     */
    void EnsureTargetStatus() const;
    /** @brief Adds a dropped line to the open run, or starts a new run when the cause differs. */
    void Drop(DropCause cause, size_t lineNumber);

    std::vector<ParseError> &mErrors; // NOLINT(cppcoreguidelines-avoid-const-or-ref-data-members)
    size_t mMaxRecordBytes;
    bool mKeepRawText;
    bool mOpen = false;
    /** @brief True after a header that opened no record because its format names no target. */
    bool mHeaderWithoutTarget = false;
    bool mByteLimitReached = false;
    mutable bool mStatusKnown = false;
    mutable bool mAccepts = false;
    mutable ContinuationSpliceOutcome mTargetStatus = ContinuationSpliceOutcome::MissingTarget;
    KeyId mTarget = INVALID_KEY_ID;
    size_t mFirstLine = 0;
    size_t mLastLine = 0;
    size_t mPendingBlanks = 0;
    Run mRun;
    std::vector<CompactLogValue> mValues;
    std::string mContinuation;
    std::string mRawText;
};

} // namespace loglib::internal
