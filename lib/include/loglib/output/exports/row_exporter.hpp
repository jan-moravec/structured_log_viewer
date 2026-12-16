/**
 * @brief Writes table rows in several formats.
 *
 * ExportRows takes an ExportRequest, which names the table, the rows, the columns and the format, and writes the rows
 * to an ExportSink as JSON Lines, CSV, their original lines or Markdown. It reports progress and stops when its stop
 * token is triggered.
 *
 * This is part of the output module.
 */
#pragma once

#include "loglib/core/stop_token.hpp"
#include "loglib/output/exports/export_sink.hpp"
#include "loglib/table/log_table.hpp"

#include <cstddef>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

namespace loglib
{

/**
 * @brief The formats rows can be exported in. The values are stored in saved settings, so new formats go at the end.
 *
 * RawLines writes the original line of each row.
 */
enum class ExportFormat : int
{
    JsonLines = 0,
    Csv = 1,
    RawLines = 2,
    Markdown = 3,
};

/** @brief The usual file extension of a format, without the dot: jsonl, csv, log or md. */
[[nodiscard]] std::string_view FileExtension(ExportFormat format) noexcept;

/**
 * @brief Everything one export writes, in one object that owns its row and column lists and can be handed to a worker
 * thread.
 */
struct ExportRequest
{
    ExportFormat format = ExportFormat::JsonLines;

    /**
     * @brief The table, which is borrowed. It must stay alive and unchanged during the export. A worker thread may read
     * it as long as nothing writes to it.
     */
    const LogTable *table = nullptr;

    /**
     * @brief The rows of the table to export, in output order. Filtering and sorting have already been applied. Rows
     * past the end of the table are skipped.
     */
    std::vector<std::size_t> rows;

    /**
     * @brief The columns to write, as indices into the columns of the table layout, in output order.
     *
     * CSV and Markdown use them, and so does JSON Lines when includeAllFieldsForJson is off. The raw line format does
     * not.
     */
    std::vector<std::size_t> columns;

    /**
     * @brief With true, JSON Lines writes every field of the row. Otherwise it writes only the listed columns. Other
     * formats ignore it.
     */
    bool includeAllFieldsForJson = true;

    /** @brief With true, CSV and Markdown start with a header row. Other formats ignore it. */
    bool includeHeaderRow = true;

    /** @brief Cancels the export. It is checked every few rows, and ExportRows then throws OperationCancelled. */
    StopToken stopToken;

    /** @brief Called with the rows done and the total, in order and one call at a time. May be empty. */
    RowProgressCallback progress;
};

/**
 * @brief Writes the rows of a request to the sink, in row order.
 *
 * Several threads turn the rows into text, so the cells are read from more than one thread, but the sink and the
 * progress callback of the request are called by one thread at a time. The stop token of the request is checked every
 * few rows and OperationCancelled is thrown when a stop is requested. Throws std::invalid_argument, before anything is
 * written, for a format value that is not one of the enumerators.
 *
 * Finish is not called on the sink. The caller does that after a successful export, so that an exception during the
 * export lets ~FileSink delete the temporary file.
 */
void ExportRows(const ExportRequest &request, ExportSink &sink);

/**
 * @brief Adds one field to a CSV line, as RFC 4180 describes.
 *
 * The field is put in quotes when it contains a comma, a quote or a line break, and quotes inside are doubled. A value
 * that starts with = or @ is quoted and gets a ' in front, so that spreadsheets do not run it as a formula.
 */
void AppendCsvField(std::string &out, std::string_view cell);

} // namespace loglib
