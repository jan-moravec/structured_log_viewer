/**
 * @brief Loads parsed sources into a LogTable the way the applications do.
 *
 * A parser sends its output to a sink. TableSink is the sink that appends each batch to a LogTable, keeps the parse
 * errors and counts the lines read. ParseIntoTable adds a source to the table and parses it in a FormatSpec to the end.
 * ParserOptionsFor gives the parser the table's columns and time settings, so the parser converts timestamps on its own
 * threads. FinishLoading ends type detection after the last source. Together they are the one way to fill a table from
 * a parser without an application.
 *
 * Threads: ParseIntoTable returns when the parse is done, and nothing else may touch the table until then. For a
 * FileLineSource the sink is called from the last serial stage of the parse pipeline. TBB runs that stage on any
 * thread of its pool, one call at a time and in file order, while the calling thread waits. So the table is appended
 * to on a pool thread, not on the caller's. For a StreamLineSource the streaming loop and the sink run on the calling
 * thread. Do not keep thread-affine state in a sink.
 *
 * To open a path, including compressed files and session bundles, see input/file_loading.hpp.
 *
 * This is part of the input module, which gets logs into the program.
 */
#pragma once

#include "loglib/config/format_spec.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/row_batch.hpp"
#include "loglib/core/stop_token.hpp"
#include "loglib/core/stream_line_source.hpp"
#include "loglib/parse/parse_sink.hpp"
#include "loglib/parse/parser_options.hpp"
#include "loglib/table/log_table.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace loglib
{

class BytesProducer;

/** @brief The number of parse errors a TableSink keeps. Later errors are counted and not stored. */
inline constexpr std::size_t MAX_STORED_PARSE_ERRORS = 1000;

/**
 * @brief Appends the batches of one parse to a table, and keeps its errors and line coverage.
 *
 * Use one sink for each parse. The errors of a batch are taken out of it before it is appended, so the table never
 * sees them. The table must outlive the sink and must not be used by anything else while the parse runs.
 */
class TableSink final : public ParseSink
{
public:
    explicit TableSink(LogTable &table) noexcept;

    /** @brief The key index of the table, so parser threads intern keys where the rows will read them. */
    KeyIndex &Keys() override;

    /** @brief Appends the rows, applies the column moves the append asks for and keeps the batch errors. */
    void OnBatch(RowBatch batch) override;

    void OnFinished(bool cancelled) override;

    /**
     * @brief Returns the errors collected so far and clears them.
     *
     * The sink keeps the first MAX_STORED_PARSE_ERRORS errors, so a huge file of lines that do not match cannot fill
     * the memory with messages. When more errors came, the list ends with one error that says how many were left out.
     */
    [[nodiscard]] std::vector<ParseError> TakeErrors();

    /** @brief How many parse errors the batches held, the ones that were not stored included. */
    [[nodiscard]] std::uint64_t ErrorCount() const noexcept;

    /**
     * @brief The number of physical lines this parse read, which is the highest last line number of its batches.
     *
     * It counts lines of the input, not rows. Lines of continuation, blank lines and lines that failed to parse are
     * included.
     */
    [[nodiscard]] std::uint64_t LinesConsumed() const noexcept;

    /** @brief True when the parse ended because its stop token fired. Valid after OnFinished. */
    [[nodiscard]] bool Cancelled() const noexcept;

private:
    LogTable *mTable;
    std::vector<ParseError> mErrors;
    std::uint64_t mDroppedErrors = 0;
    std::uint64_t mErrorCount = 0;
    std::uint64_t mLinesConsumed = 0;
    bool mCancelled = false;
};

/** @brief What one ParseIntoTable call found. */
struct ParseOutcome
{
    /** @brief The stored errors. See TableSink::TakeErrors. */
    std::vector<ParseError> errors;

    /** @brief How many parse errors the parse found, the ones that errors does not hold included. */
    std::uint64_t errorCount = 0;

    /** @brief The physical lines the parse read. See TableSink::LinesConsumed. */
    std::uint64_t linesConsumed = 0;

    /** @brief True when the stop token ended the parse early. The table holds the rows that arrived. */
    bool cancelled = false;
};

/**
 * @brief Parser options that match what the table expects: its columns, its source time settings and the given stop
 * token. ParseIntoTable fixes the clock of a file parse at the table's reference time.
 *
 * With them the parser converts the table's time columns, and the keys that the table makes time columns from their
 * name, while it parses. Without them the rows are still correct, but the table converts the columns itself, which is
 * slower. Set threads, the batch size or other options on the result before parsing.
 */
[[nodiscard]] ParserOptions ParserOptionsFor(const LogTable &table, StopToken stop = {});

/**
 * @brief Adds a file source to the table and parses it in the given format to the end before returning.
 *
 * The source is added with LogTable::AddSource, so a table that already holds sources appends to them. The table owns
 * the source from here on. Errors in the data are returned in the outcome. Resource failures and OperationCancelled
 * propagate. A parse that throws has already finished its sink, and the table holds the rows that arrived.
 *
 * The parse has one source time setting: the zone from options, and a clock fixed at the table's reference time in
 * place of the clock in options. So the rows the parser converts and the rows the table converts agree.
 */
ParseOutcome ParseIntoTable(
    LogTable &table, std::unique_ptr<FileLineSource> source, const FormatSpec &format, const ParserOptions &options
);

/**
 * @brief Like the file overload, for a stream read from producer. The readAhead bytes, already taken from the producer
 * by format detection, are parsed first. The parse ends with the stream or when the stop token fires. The caller owns
 * the producer and keeps it alive until this returns.
 */
ParseOutcome ParseIntoTable(
    LogTable &table,
    BytesProducer &producer,
    std::unique_ptr<StreamLineSource> source,
    const FormatSpec &format,
    const ParserOptions &options,
    std::string readAhead = {}
);

/**
 * @brief Finishes type detection after the last source and moves the level columns into place.
 *
 * Call it once, after the last ParseIntoTable. Columns that are still undecided get their final type. A view that must
 * announce column moves calls LogTable::FinishTypeDetection and LogTable::MoveColumn itself instead.
 *
 * @return The problems the table found while deciding column types.
 */
[[nodiscard]] std::vector<ParseError> FinishLoading(LogTable &table);

} // namespace loglib
