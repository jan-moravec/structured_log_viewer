#include "loglib/output/exports/row_exporter.hpp"

#include <loglib/core/key_index.hpp>
#include <loglib/core/line_source.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/output/internal/normalized_json_row.hpp>
#include <loglib/output/internal/ordered_chunks.hpp>

#include <fmt/format.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace loglib
{

namespace
{

/** The rows that one thread writes as a unit. Cancellation is checked and progress is reported once for each. */
constexpr size_t STOP_POLL_INTERVAL_ROWS = 4096;

/** Throws OperationCancelled when a stop was requested. Called between chunks of rows. */
void PollStop(const loglib::StopToken &token)
{
    if (token.StopRequested())
    {
        throw OperationCancelled{"Export cancelled by user"};
    }
}

/**
 * Writes the text of every requested row that still exists to the sink, in row order. The rows are cut into chunks, and
 * each thread turns a chunk into text with its own Worker, made by makeWorker. writeRow(worker, sourceRow, text)
 * appends one row to text. Rows past the end of the table, for example after a live-tail eviction, are skipped.
 * Cancellation is checked before each chunk and progress is reported after each one, in order and one call at a time.
 */
template <typename Worker, typename MakeWorker, typename WriteRow>
void WriteRows(
    const ExportRequest &request,
    size_t lineCount,
    ExportSink &sink,
    const loglib::StopToken &stopToken,
    const RowProgressCallback &progress,
    MakeWorker makeWorker,
    WriteRow writeRow
)
{
    const size_t total = request.rows.size();
    loglib::internal::WriteInOrderedChunks<Worker>(
        total,
        STOP_POLL_INTERVAL_ROWS,
        makeWorker,
        [&] { PollStop(stopToken); },
        [&](Worker &worker, size_t first, size_t count, std::string &text) {
            const loglib::LogTable::StreamReadScope readScope = request.table->LockStreamsForReading();
            for (size_t slot = first; slot < first + count; ++slot)
            {
                const size_t sourceRow = request.rows[slot];
                if (sourceRow < lineCount)
                {
                    writeRow(worker, sourceRow, text);
                }
            }
        },
        [&](size_t first, size_t count, const std::string &text) {
            if (!text.empty())
            {
                sink.Write(text);
            }
            const size_t done = first + count;
            if (progress && (done % STOP_POLL_INTERVAL_ROWS) == 0)
            {
                progress(done, total);
            }
        }
    );
    if (progress)
    {
        progress(total, total);
    }
}

// -----------------------------------------------------------------
// JSON Lines
// -----------------------------------------------------------------

void WriteJsonLines(
    const ExportRequest &request, ExportSink &sink, const StopToken &stopToken, const RowProgressCallback &progress
)
{
    assert(request.table != nullptr);
    const auto &table = *request.table;
    const auto &data = table.Data();
    const auto &lines = data.Lines();

    WriteRows<loglib::internal::NormalizedJsonRowWriter>(
        request,
        lines.size(),
        sink,
        stopToken,
        progress,
        [&] {
            return request.includeAllFieldsForJson ? loglib::internal::NormalizedJsonRowWriter(table)
                                                   : loglib::internal::NormalizedJsonRowWriter(table, request.columns);
        },
        [&](loglib::internal::NormalizedJsonRowWriter &writer, size_t sourceRow, std::string &text) {
            writer.Append(lines[sourceRow], text);
            text.push_back('\n');
        }
    );
}

// -----------------------------------------------------------------
// CSV (RFC 4180)
// -----------------------------------------------------------------

/** True if the cell starts with a character that a spreadsheet reads as a formula or a data exchange command. */
[[nodiscard]] bool IsFormulaTrigger(std::string_view cell) noexcept
{
    return !cell.empty() && (cell.front() == '=' || cell.front() == '@');
}

} // namespace

void AppendCsvField(std::string &out, std::string_view cell)
{
    const bool formulaTrigger = IsFormulaTrigger(cell);
    const bool hasSpecial = cell.find_first_of(",\"\r\n") != std::string_view::npos;
    const bool needsQuote = hasSpecial || formulaTrigger;
    if (!needsQuote)
    {
        out.append(cell);
        return;
    }
    out.push_back('"');
    if (formulaTrigger)
    {
        // The leading apostrophe forces literal spreadsheet text.
        out.push_back('\'');
    }
    // Text between quotes goes out in one call per run.
    std::string_view rest = cell;
    for (std::size_t quote = rest.find('"'); quote != std::string_view::npos; quote = rest.find('"'))
    {
        out.append(rest.substr(0, quote + 1));
        out.push_back('"');
        rest.remove_prefix(quote + 1);
    }
    out.append(rest);
    out.push_back('"');
}

namespace
{

void WriteCsv(
    const ExportRequest &request, ExportSink &sink, const StopToken &stopToken, const RowProgressCallback &progress
)
{
    assert(request.table != nullptr);
    const auto &table = *request.table;
    const auto &columns = table.Layout().Columns();
    const auto &lines = table.Data().Lines();

    if (request.includeHeaderRow)
    {
        std::string scratch;
        bool first = true;
        for (const size_t col : request.columns)
        {
            if (!first)
            {
                scratch.push_back(',');
            }
            first = false;
            if (col < columns.size())
            {
                AppendCsvField(scratch, columns[col].header);
            }
        }
        // Use LF consistently across export formats.
        scratch.push_back('\n');
        sink.Write(scratch);
    }

    WriteRows<std::string>(
        request,
        lines.size(),
        sink,
        stopToken,
        progress,
        [] { return std::string{}; },
        [&](std::string &cellBuffer, size_t sourceRow, std::string &text) {
            bool first = true;
            for (const size_t col : request.columns)
            {
                if (!first)
                {
                    text.push_back(',');
                }
                first = false;
                cellBuffer.clear();
                const std::string_view formatted = table.GetValueOrFormatted(sourceRow, col, cellBuffer);
                AppendCsvField(text, formatted);
            }
            text.push_back('\n');
        }
    );
}

// -----------------------------------------------------------------
// Raw lines
// -----------------------------------------------------------------

void WriteRawLines(
    const ExportRequest &request, ExportSink &sink, const StopToken &stopToken, const RowProgressCallback &progress
)
{
    assert(request.table != nullptr);
    const auto &lines = request.table->Data().Lines();

    WriteRows<std::monostate>(
        request,
        lines.size(),
        sink,
        stopToken,
        progress,
        [] { return std::monostate{}; },
        [&](std::monostate &, size_t sourceRow, std::string &text) {
            const auto &line = lines[sourceRow];
            const auto *lineSource = line.Source();
            if (lineSource == nullptr)
            {
                return;
            }
            // Skip unavailable source rows, but let sink failures abort.
            const size_t rowStart = text.size();
            try
            {
                lineSource->AppendRawLine(line.LineId(), text);
            }
            catch (const std::exception &)
            {
                text.resize(rowStart);
                return;
            }
            text.push_back('\n');
        }
    );
}

// -----------------------------------------------------------------
// Markdown table
// -----------------------------------------------------------------

/** Escapes pipes and backslashes and turns line breaks and tabs into spaces, for a one-line table cell. */
void AppendMarkdownCell(std::string &out, std::string_view cell)
{
    // Text without a special character goes out in one call per run.
    std::size_t runStart = 0;
    for (std::size_t i = 0; i < cell.size(); ++i)
    {
        const char c = cell[i];
        if (c != '|' && c != '\\' && c != '\n' && c != '\r' && c != '\t')
        {
            continue;
        }
        out.append(cell.data() + runStart, i - runStart);
        runStart = i + 1;
        if (c == '|')
        {
            out.append("\\|");
        }
        else if (c == '\\')
        {
            out.append("\\\\");
        }
        else
        {
            out.push_back(' ');
        }
    }
    out.append(cell.data() + runStart, cell.size() - runStart);
}

void WriteMarkdown(
    const ExportRequest &request, ExportSink &sink, const StopToken &stopToken, const RowProgressCallback &progress
)
{
    assert(request.table != nullptr);
    const auto &table = *request.table;
    const auto &columns = table.Layout().Columns();
    const auto &lines = table.Data().Lines();

    if (request.includeHeaderRow && !request.columns.empty())
    {
        std::string scratch;
        // Header row.
        scratch.push_back('|');
        for (const size_t col : request.columns)
        {
            scratch.push_back(' ');
            if (col < columns.size())
            {
                AppendMarkdownCell(scratch, columns[col].header);
            }
            scratch.append(" |");
        }
        scratch.push_back('\n');
        // Separator row.
        scratch.push_back('|');
        for (size_t i = 0; i < request.columns.size(); ++i)
        {
            scratch.append(" --- |");
        }
        scratch.push_back('\n');
        sink.Write(scratch);
    }

    WriteRows<std::string>(
        request,
        lines.size(),
        sink,
        stopToken,
        progress,
        [] { return std::string{}; },
        [&](std::string &cellBuffer, size_t sourceRow, std::string &text) {
            text.push_back('|');
            for (const size_t col : request.columns)
            {
                text.push_back(' ');
                cellBuffer.clear();
                const std::string_view formatted = table.GetValueOrFormatted(sourceRow, col, cellBuffer);
                AppendMarkdownCell(text, formatted);
                text.append(" |");
            }
            text.push_back('\n');
        }
    );
}

} // namespace

// Compiler warnings catch missing enum cases; assert handles bad values.
std::string_view FileExtension(ExportFormat format) noexcept
{
    switch (format)
    {
    case ExportFormat::JsonLines:
        return "jsonl";
    case ExportFormat::Csv:
        return "csv";
    case ExportFormat::RawLines:
        return "log";
    case ExportFormat::Markdown:
        return "md";
    }
    assert(false && "unknown ExportFormat");
    return "jsonl";
}

void ExportRows(
    const ExportRequest &request, ExportSink &sink, const StopToken &stopToken, const RowProgressCallback &progress
)
{
    switch (request.format)
    {
    case ExportFormat::JsonLines:
        WriteJsonLines(request, sink, stopToken, progress);
        return;
    case ExportFormat::Csv:
        WriteCsv(request, sink, stopToken, progress);
        return;
    case ExportFormat::RawLines:
        WriteRawLines(request, sink, stopToken, progress);
        return;
    case ExportFormat::Markdown:
        WriteMarkdown(request, sink, stopToken, progress);
        return;
    }
    throw std::invalid_argument("ExportRows: unknown export format");
}

} // namespace loglib
