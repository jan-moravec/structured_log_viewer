#include "commands.hpp"

#include "console.hpp"
#include "diagnostics.hpp"
#include "load_table.hpp"
#include "platform.hpp"
#include "session_config.hpp"

#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/query/row_ordering.hpp>
#include <loglib/table/log_table.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace slp
{

namespace
{

[[nodiscard]] loglib::ExportFormat ToExportFormat(QueryFormat format) noexcept
{
    switch (format)
    {
    case QueryFormat::Jsonl:
        return loglib::ExportFormat::JsonLines;
    case QueryFormat::Csv:
        return loglib::ExportFormat::Csv;
    case QueryFormat::Markdown:
        return loglib::ExportFormat::Markdown;
    case QueryFormat::Snapshot:
        return loglib::ExportFormat::RawLines;
    }
    return loglib::ExportFormat::JsonLines;
}

/** @brief The part of the rows that a query shows, as positions from begin up to end. */
struct RowWindow
{
    std::size_t begin = 0;
    std::size_t end = 0;
};

/** The part of the rows that the paging options select: skip or keep the tail first, then apply the limit. */
[[nodiscard]] RowWindow PageWindow(const QueryOptions &options, std::size_t rowCount)
{
    std::size_t begin = 0;
    if (options.last)
    {
        begin = rowCount - static_cast<std::size_t>(std::min<std::uint64_t>(*options.last, rowCount));
    }
    else if (options.offset)
    {
        begin = static_cast<std::size_t>(std::min<std::uint64_t>(*options.offset, rowCount));
    }
    std::size_t end = rowCount;
    if (options.limit)
    {
        end = begin + static_cast<std::size_t>(std::min<std::uint64_t>(*options.limit, rowCount - begin));
    }
    return {.begin = begin, .end = end};
}

/** @brief Keeps only the rows of @p window, in their order. */
void ApplyWindow(const RowWindow &window, std::vector<std::size_t> &rows)
{
    rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(window.end), rows.end());
    rows.erase(rows.begin(), rows.begin() + static_cast<std::ptrdiff_t>(window.begin));
}

/** @brief Replaces @p rows by the rows of @p window in the session sort order. The rest is not sorted. */
void SortRows(
    const loglib::LogTable &table, const SortChoice &sort, const RowWindow &window, std::vector<std::size_t> &rows
)
{
    const loglib::RowOrdering ordering(table, sort.columnIndex, sort.direction);
    // The permutation holds positions within rows, not row indices. It is turned into the rows in place.
    std::vector<std::size_t> sorted =
        ordering.PermuteWindow(std::span<const std::size_t>{rows}, window.begin, window.end);
    for (std::size_t &position : sorted)
    {
        position = rows[position];
    }
    rows = std::move(sorted);
}

/** Lets the callback write to the output option's file or to stdout. A failed write is an output failure. */
[[nodiscard]] std::optional<Failure> WriteOutput(
    const QueryOptions &options, const Console &console, const std::function<void(loglib::ExportSink &)> &write
)
{
    const bool toStdout = options.output == "-" || options.output.empty();
    const bool toDevice = !toStdout && IsDeviceOrPipe(options.output);
    if (!toStdout && !toDevice)
    {
        std::error_code ec;
        if (std::filesystem::exists(options.output, ec) && !options.force)
        {
            return console.Fail(
                ExitCode::Output, std::format("output '{}' already exists; pass --force to overwrite.", options.output)
            );
        }
    }
    try
    {
        if (toStdout)
        {
            // A closed pipe gives BrokenPipe, which main treats as success.
            loglib::StreamSink sink(console.Out());
            write(sink);
            sink.Finish();
        }
        else if (toDevice)
        {
            const FileHandle device = OpenOutputFile(options.output, false);
            if (!device)
            {
                return console.Fail(ExitCode::Output, std::format("could not open output '{}'.", options.output));
            }
            loglib::StreamSink sink(device.get());
            write(sink);
            sink.Finish();
        }
        else
        {
            loglib::FileSink sink(options.output);
            write(sink);
            sink.Finish();
        }
    }
    catch (const std::runtime_error &ex)
    {
        return console.Fail(ExitCode::Output, ex.what());
    }
    return std::nullopt;
}

} // namespace

ExitCode RunQuery(
    const QueryOptions &options, const GlobalOptions &global, Console &console, const RuntimeContext &runtime
)
{
    if (auto failure = CheckSaveTargets(options.save, options.input, global, options.force, QueryOptions::NAME))
    {
        return console.Report(*failure);
    }
    const auto parseStarted = std::chrono::steady_clock::now();
    auto loaded = LoadTable(global, options.input, console, runtime);
    if (!loaded)
    {
        return console.Report(loaded.error());
    }
    loglib::LogTable &table = loaded->table;
    console.Stage("parse", table.RowCount(), parseStarted);

    auto session =
        ApplySessionConfiguration(options.filter, options.view, loaded->view, table, runtime, QueryOptions::NAME);
    if (!session)
    {
        return console.Report(session.error());
    }
    if (auto failure = CheckLoadedFilter(options.filter, *session, table, QueryOptions::NAME))
    {
        return console.Report(*failure);
    }

    const auto filterStarted = std::chrono::steady_clock::now();
    const auto compiled = loglib::CompileFilter(session->expression, table);
    std::vector<std::size_t> rows = loglib::FilterAcceptedRows(table, compiled);
    console.Stage("filter", rows.size(), filterStarted);

    // The count is that of every match, so paging and sorting do not matter to it.
    const std::size_t matches = rows.size();
    // A sorted query that shows only some rows sorts only those.
    const RowWindow window = PageWindow(options, rows.size());
    if (options.count)
    {
        rows.clear();
    }
    else if (session->sort)
    {
        const auto sortStarted = std::chrono::steady_clock::now();
        const std::size_t sortedRows = rows.size();
        SortRows(table, *session->sort, window, rows);
        console.Stage("sort", sortedRows, sortStarted);
    }
    else
    {
        ApplyWindow(window, rows);
    }
    console.ParseErrors(loaded->parseErrors, loaded->parseErrorCount);

    // An interrupted run writes nothing.
    runtime.ThrowIfStopped();
    // Saved configuration is the effective one; it does not depend on paging or output.
    if (auto failure = SaveSessionFiles(options.save, options.input, global, *loaded, *session))
    {
        return console.Report(*failure);
    }

    const bool empty = options.count ? matches == 0 : rows.empty();
    if (options.count)
    {
        if (auto failure = WriteOutput(options, console, [matches](loglib::ExportSink &sink) {
                sink.Write(std::to_string(matches) + '\n');
            }))
        {
            return console.Report(*failure);
        }
    }
    else
    {
        if (options.noHeader && options.outputFormat != QueryFormat::Csv &&
            options.outputFormat != QueryFormat::Markdown)
        {
            console.Warn("'--no-header' has no effect for this output format");
        }

        loglib::ExportRequest request;
        request.format = ToExportFormat(options.outputFormat);
        request.rows = std::move(rows);
        request.columns = session->visibleColumns;
        request.includeAllFieldsForJson = !options.jsonVisibleOnly;
        // An empty log has no columns, and a header without columns would be a blank line.
        request.includeHeaderRow = !options.noHeader && !session->visibleColumns.empty();
        request.table = &table;
        request.stopToken = runtime.stop;
        const auto exportStarted = std::chrono::steady_clock::now();
        const std::size_t exportRows = request.rows.size();
        if (auto failure = WriteOutput(options, console, [&request](loglib::ExportSink &sink) {
                loglib::ExportRows(request, sink);
            }))
        {
            return console.Report(*failure);
        }
        console.Stage("export", exportRows, exportStarted);
    }

    if (options.strict && !loaded->parseErrors.empty())
    {
        return ExitCode::Data;
    }
    return empty && !options.allowEmpty ? ExitCode::Empty : ExitCode::Success;
}

} // namespace slp
