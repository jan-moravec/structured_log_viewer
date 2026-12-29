#include <loglib_test/format_specs.hpp>
#include <loglib_test/producers.hpp>

#include <loglib/config/column.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/temp_dir.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/**
 * A sink with no Qt in it. It runs on the pipeline thread and passes each batch to another thread through a queue,
 * which is how a viewer receives rows.
 */
class HandOffSink final : public ParseSink
{
public:
    explicit HandOffSink(KeyIndex &keys)
        : mKeys(&keys)
    {
    }

    KeyIndex &Keys() override
    {
        return *mKeys;
    }

    void OnBatch(RowBatch batch) override
    {
        {
            const std::scoped_lock lock(mMutex);
            mQueue.push_back(std::move(batch));
        }
        mReady.notify_one();
    }

    void OnFinished(bool /*cancelled*/) override
    {
        {
            const std::scoped_lock lock(mMutex);
            mFinished = true;
        }
        mReady.notify_one();
    }

    /** Waits for the next batch. Returns nothing once the parse has finished and the queue is empty. */
    std::optional<RowBatch> Next()
    {
        std::unique_lock lock(mMutex);
        mReady.wait(lock, [&] { return !mQueue.empty() || mFinished; });
        if (mQueue.empty())
        {
            return std::nullopt;
        }
        RowBatch batch = std::move(mQueue.front());
        mQueue.pop_front();
        return batch;
    }

private:
    KeyIndex *mKeys;
    std::mutex mMutex;
    std::condition_variable mReady;
    std::deque<RowBatch> mQueue;
    bool mFinished = false;
};

/** Collects an export in memory. */
class MemorySink final : public ExportSink
{
public:
    void Write(std::string_view bytes) override
    {
        mBytes += bytes;
    }

    void Finish() override
    {
    }

    [[nodiscard]] const std::string &Bytes() const noexcept
    {
        return mBytes;
    }

private:
    std::string mBytes;
};

} // namespace

TEST_CASE(
    "A reader thread appends batches and reads cells while an enumeration column is demoted", "[concurrent_reader]"
)
{
    constexpr int STABLE_ROWS = 600;
    constexpr int TOTAL_ROWS = 3000;
    std::string bytes;
    for (int i = 0; i < TOTAL_ROWS; ++i)
    {
        // The first rows hold four service names, so the column becomes an enumeration. After that every row has a new
        // name, which overflows the dictionary and demotes the column.
        const std::string service =
            i < STABLE_ROWS ? "svc-" + std::to_string(i % 4) : "svc-unique-" + std::to_string(i);
        bytes += R"({"id":)" + std::to_string(i) + R"(,"svc":")" + service + R"(","msg":"message )" +
                 std::to_string(i) + "\"}\n";
    }

    auto producer = std::make_unique<InMemoryBytesProducer>(bytes, 512);
    auto source = std::make_unique<StreamLineSource>("memory.log");
    StreamLineSource *sourcePtr = source.get();

    LogTable table;
    table.SetEnumValueCap(8);
    table.AddSource(std::move(source));
    HandOffSink sink(table.Keys());

    std::exception_ptr parseFailure;
    std::thread pipeline([&] {
        try
        {
            ParseStream(*producer, *sourcePtr, JsonSpec(), sink, ParserOptions{});
        }
        catch (...)
        {
            parseFailure = std::current_exception();
        }
    });

    // The table belongs to this thread. It appends each batch and then reads every cell that exists so far.
    std::size_t cellsRead = 0;
    std::size_t badCells = 0;
    bool sawEnumeration = false;
    bool sawDemotion = false;
    while (std::optional<RowBatch> batch = sink.Next())
    {
        const LogTable::AppendBatchResult result = table.AppendBatch(std::move(*batch));
        for (const ColumnEvent &event : result.events)
        {
            sawDemotion = sawDemotion || event.kind == ColumnEvent::Kind::EnumDemoted;
        }
        const std::size_t columns = table.ColumnCount();
        for (std::size_t column = 0; column < columns; ++column)
        {
            sawEnumeration = sawEnumeration || (table.ColumnHeader(column) == "svc" &&
                                                table.Layout().Columns().at(column).type == ColumnType::Enumeration);
        }
        for (std::size_t row = 0; row < table.RowCount(); ++row)
        {
            for (std::size_t column = 0; column < columns; ++column)
            {
                const std::string text = table.FormattedValueAt(row, column);
                static_cast<void>(table.EnumValueIdAt(row, column));
                ++cellsRead;
                if (table.ColumnHeader(column) == "id" && text != std::to_string(row))
                {
                    ++badCells;
                }
            }
        }
    }
    pipeline.join();
    if (parseFailure)
    {
        std::rethrow_exception(parseFailure);
    }
    static_cast<void>(table.FinishTypeDetection());

    REQUIRE(table.RowCount() == TOTAL_ROWS);
    CHECK(badCells == 0);
    CHECK(cellsRead > 0);
    // The reader saw the column as an enumeration and then saw it demoted, so the reads did cover both states.
    CHECK(sawEnumeration);
    CHECK(sawDemotion);

    // After the demotion the column holds its text again, whatever it was when a row was read.
    std::size_t svcColumn = table.ColumnCount();
    for (std::size_t column = 0; column < table.ColumnCount(); ++column)
    {
        if (table.ColumnHeader(column) == "svc")
        {
            svcColumn = column;
        }
    }
    REQUIRE(svcColumn < table.ColumnCount());
    CHECK(table.Layout().Columns().at(svcColumn).type != ColumnType::Enumeration);
    CHECK(table.FormattedValueAt(0, svcColumn) == "svc-0");
    CHECK(table.FormattedValueAt(STABLE_ROWS - 1, svcColumn) == "svc-3");
    CHECK(table.FormattedValueAt(TOTAL_ROWS - 1, svcColumn) == "svc-unique-" + std::to_string(TOTAL_ROWS - 1));
}

TEST_CASE("A table can be exported while another thread adds lines and keys to its source", "[concurrent_reader]")
{
    constexpr int ROWS = 3000;
    std::string bytes;
    for (int i = 0; i < ROWS; ++i)
    {
        // The escaped quote gives every row a value with text of its own.
        bytes += R"({"id":)" + std::to_string(i) + R"(,"msg":"message \")" + std::to_string(i) + "\\\"\"}\n";
    }
    auto source = std::make_unique<StreamLineSource>("memory.log");
    StreamLineSource *sourcePtr = source.get();
    LogTable table;
    table.AddSource(std::move(source));
    HandOffSink sink(table.Keys());
    InMemoryBytesProducer producer(bytes, 512);
    ParseStream(producer, *sourcePtr, JsonSpec(), sink, ParserOptions{});
    while (std::optional<RowBatch> batch = sink.Next())
    {
        table.AppendBatch(std::move(*batch));
    }
    REQUIRE(table.RowCount() == ROWS);

    ExportRequest request;
    request.table = &table;
    request.rows.resize(ROWS);
    std::iota(request.rows.begin(), request.rows.end(), std::size_t{0});
    request.columns = {0, 1};
    const auto exportAs = [&](ExportFormat format) {
        request.format = format;
        MemorySink written;
        ExportRows(request, written);
        return written.Bytes();
    };
    const std::string jsonBefore = exportAs(ExportFormat::JsonLines);
    const std::string csvBefore = exportAs(ExportFormat::Csv);

    // A parser does this during a live tail that is paused. Its rows wait, so the table itself does not change.
    std::atomic<bool> stop = false;
    std::atomic<std::size_t> linesAdded = 0;
    KeyIndex &keys = table.Keys();
    std::thread parser([&] {
        while (!stop)
        {
            const std::string number = std::to_string(linesAdded);
            static_cast<void>(sourcePtr->AppendLine("later line " + number, "text " + number));
            static_cast<void>(keys.GetOrInsert("later key " + number));
            ++linesAdded;
            // Paces the writer, which would fill the memory otherwise.
            std::this_thread::sleep_for(std::chrono::microseconds(10));
        }
    });
    CHECK(test_common::WaitUntil([&] { return linesAdded > 0; }));
    const std::size_t addedBefore = linesAdded;
    std::string json;
    std::string csv;
    // One export can be shorter than the pause of the writer, which depends on the clock of the system.
    CHECK(test_common::WaitUntil([&] {
        json = exportAs(ExportFormat::JsonLines);
        csv = exportAs(ExportFormat::Csv);
        return linesAdded > addedBefore;
    }));
    const test_common::TempDir folder("concurrent_reader");
    const std::filesystem::path bundle = folder.Path() / "tail.slvbundle";
    WriteSessionBundle(table, LogConfiguration{.columns = table.Layout().Columns()}, bundle);
    stop = true;
    parser.join();

    CHECK(json == jsonBefore);
    CHECK(csv == csvBefore);
    CHECK(OpenFileSource(bundle).bundle.value().rowCount == ROWS);
}
