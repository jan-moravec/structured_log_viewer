#include "loglib/input/table_loader.hpp"

#include "loglib/config/log_configuration.hpp"
#include "loglib/parse/parse.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <utility>

namespace loglib
{

namespace
{

// Starts a new stream for the first source of a table and appends the later ones.
template <typename Source> void AttachSource(LogTable &table, std::unique_ptr<Source> source)
{
    if (table.Data().Sources().empty())
    {
        table.BeginStreaming(std::move(source));
    }
    else
    {
        table.AppendStreaming(std::move(source));
    }
}

ParseOutcome OutcomeOf(TableSink &sink)
{
    return ParseOutcome{
        .errors = sink.TakeErrors(),
        .errorCount = sink.ErrorCount(),
        .linesConsumed = sink.LinesConsumed(),
        .cancelled = sink.Cancelled(),
    };
}

} // namespace

TableSink::TableSink(LogTable &table) noexcept
    : mTable(&table)
{
}

KeyIndex &TableSink::Keys()
{
    return mTable->Keys();
}

void TableSink::OnStarted()
{
}

void TableSink::OnBatch(RowBatch batch)
{
    mLinesConsumed = std::max(mLinesConsumed, static_cast<std::uint64_t>(batch.lastLineNumber));
    LogTable::AppendBatchResult result = mTable->AppendBatch(std::move(batch));
    mTable->ApplyPlacements(result.placements);
    mErrorCount += result.errors.size();
    for (ParseError &error : result.errors)
    {
        if (mErrors.size() < MAX_STORED_PARSE_ERRORS)
        {
            mErrors.push_back(std::move(error));
        }
        else
        {
            ++mDroppedErrors;
        }
    }
}

void TableSink::OnFinished(bool cancelled)
{
    mCancelled = cancelled;
}

std::vector<ParseError> TableSink::TakeErrors()
{
    if (mDroppedErrors != 0)
    {
        mErrors.push_back(
            ParseError{
                .message = mDroppedErrors == 1 ? std::string("1 more parse error was not recorded.")
                                               : std::format("{} more parse errors were not recorded.", mDroppedErrors),
            }
        );
        mDroppedErrors = 0;
    }
    return std::exchange(mErrors, {});
}

std::uint64_t TableSink::ErrorCount() const noexcept
{
    return mErrorCount;
}

std::uint64_t TableSink::LinesConsumed() const noexcept
{
    return mLinesConsumed;
}

bool TableSink::Cancelled() const noexcept
{
    return mCancelled;
}

ParserOptions ParserOptionsFor(const LogTable &table, StopToken stop)
{
    ParserOptions options;
    options.stopToken = std::move(stop);
    options.columns = table.Layout().Columns();
    const TableTimeSettings &time = table.TimeSettings();
    options.defaultSourceTimeZone = time.defaultSourceZone;
    options.referenceTime = time.referenceTime;
    options.clock = time.clock;
    return options;
}

ParseOutcome ParseIntoTable(
    LogTable &table, std::unique_ptr<FileLineSource> source, const FormatSpec &format, ParserOptions options
)
{
    FileLineSource &sourceRef = *source;
    AttachSource(table, std::move(source));
    // A file parse converts with one reference time. Taking the table's, which attaching the source fixed, makes the
    // rows the parser converts agree with the rows the table converts itself.
    if (!options.referenceTime.has_value())
    {
        options.referenceTime = table.CurrentReferenceTime();
    }
    TableSink sink(table);
    ParseFile(sourceRef, format, sink, options);
    return OutcomeOf(sink);
}

ParseOutcome ParseIntoTable(
    LogTable &table,
    BytesProducer &producer,
    std::unique_ptr<StreamLineSource> source,
    const FormatSpec &format,
    const ParserOptions &options,
    std::string readAhead
)
{
    StreamLineSource &sourceRef = *source;
    AttachSource(table, std::move(source));
    TableSink sink(table);
    ParseStream(producer, sourceRef, format, sink, options, std::move(readAhead));
    return OutcomeOf(sink);
}

void FinishLoading(LogTable &table)
{
    table.ApplyPlacements(table.FinalizeAutoDetection().placements);
}

} // namespace loglib
