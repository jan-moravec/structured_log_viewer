#include <loglib_test/sinks.hpp>

#include <iterator>
#include <utility>

namespace loglib_test
{

loglib::KeyIndex &CollectingSink::Keys()
{
    return keys;
}

void CollectingSink::OnBatch(loglib::RowBatch batch)
{
    if (fileSource != nullptr)
    {
        fileSource->AppendLineOffsets(batch.localLineOffsets);
        for (const loglib::MultiLineRecordSpan &span : batch.multiLineSpans)
        {
            fileSource->RegisterMultiLineRecord(span.headerLineId, span.lastLineId);
        }
    }
    batches.push_back(std::move(batch));
}

void CollectingSink::OnFinished(bool wasCancelled)
{
    ++finishedCalls;
    cancelled = wasCancelled;
}

std::vector<const loglib::LogLine *> CollectingSink::Lines() const
{
    std::vector<const loglib::LogLine *> lines;
    for (const loglib::RowBatch &batch : batches)
    {
        for (const loglib::LogLine &line : batch.lines)
        {
            lines.push_back(&line);
        }
    }
    return lines;
}

std::vector<loglib::ParseError> CollectingSink::Errors() const
{
    std::vector<loglib::ParseError> errors;
    for (const loglib::RowBatch &batch : batches)
    {
        errors.insert(errors.end(), batch.errors.begin(), batch.errors.end());
    }
    return errors;
}

std::size_t CollectingSink::RowCount() const
{
    std::size_t rows = 0;
    for (const loglib::RowBatch &batch : batches)
    {
        rows += batch.lines.size();
    }
    return rows;
}

std::size_t CollectingSink::LastLineNumber() const
{
    return batches.empty() ? 0 : batches.back().lastLineNumber;
}

loglib::KeyIndex &CountingSink::Keys()
{
    return mKeys;
}

void CountingSink::OnBatch(loglib::RowBatch batch)
{
    batches.fetch_add(1, std::memory_order_relaxed);
    rows.fetch_add(batch.lines.size(), std::memory_order_relaxed);
    errors.fetch_add(batch.errors.size(), std::memory_order_relaxed);
}

void CountingSink::OnFinished(bool wasCancelled)
{
    cancelled.store(wasCancelled, std::memory_order_release);
    finished.store(true, std::memory_order_release);
}

} // namespace loglib_test
