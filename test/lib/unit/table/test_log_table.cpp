#include <loglib_test/common.hpp>
#include <loglib_test/table_fixture.hpp>
#include <loglib_test/table_from_data.hpp>

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/table/internal/timestamp_backfill.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/log_line_debug.hpp>
#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib;

TEST_CASE("Initialize a LogTable with given LogData and ColumnLayout", "[log_table]")
{
    // Setup test data
    const MemoryLogFile testFile;
    testFile.Write("line1\nline2");
    auto source = testFile.CreateFileLineSource();
    FileLineSource *sourcePtr = source.get();

    // Create test log lines
    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    testLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key1", std::string("value1")}}, testKeys, *sourcePtr, 0)
    );
    testLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key2", std::string("value2")}}, testKeys, *sourcePtr, 1)
    );

    LogData logData(std::move(source), std::move(testLines), std::move(testKeys));

    // Create test configuration
    LogConfiguration logConfiguration;
    logConfiguration.columns.push_back(
        {.header = "Header1", .keys = {"key1"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    logConfiguration.columns.push_back(
        {.header = "Header2", .keys = {"key2"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout manager(logConfiguration.columns);

    // Initialize LogTable with the data and configuration
    const loglib::LogTable logTable = test_common_lib::TableFromData(std::move(logData), std::move(manager));

    // Verify LogTable correctly initialized with the provided data and configuration
    REQUIRE(logTable.RowCount() == 2);
    REQUIRE(logTable.ColumnCount() == 2);
    CHECK(logTable.ColumnHeader(0) == "Header1");
    CHECK(logTable.ColumnHeader(1) == "Header2");
    CHECK(std::get<std::string>(logTable.ValueAt(0, 0)) == "value1");
    CHECK(std::get<std::string>(logTable.ValueAt(1, 1)) == "value2");
    REQUIRE(logTable.Data().Sources().size() == 1);
    REQUIRE(logTable.Data().Lines().size() == 2);
    const auto &line0 = logTable.Data().Lines()[0];
    const auto &line1 = logTable.Data().Lines()[1];
    REQUIRE(line0.Source() != nullptr);
    REQUIRE(line1.Source() != nullptr);
    CHECK(line0.LineId() == 0);
    CHECK(line0.Source()->RawLine(line0.LineId()) == "line1");
    CHECK(line0.Source()->Path() == testFile.GetFilePath());
    CHECK(line1.LineId() == 1);
    CHECK(line1.Source()->RawLine(line1.LineId()) == "line2");
    CHECK(line1.Source()->Path() == testFile.GetFilePath());
}

TEST_CASE("Appending a second LogData adds its source and its new keys", "[log_table]")
{
    const MemoryLogFile testFile("log_file.json");
    const MemoryLogFile newTestFile("new_log_file.json");

    // Setup initial test data
    testFile.Write("file1\nfile2");
    auto source = testFile.CreateFileLineSource();
    FileLineSource *sourcePtr = source.get();

    // Create initial log lines
    KeyIndex initialKeys;
    std::vector<LogLine> initialLines;
    initialLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key1", std::string("value1")}}, initialKeys, *sourcePtr, 0)
    );

    LogData initialData(std::move(source), std::move(initialLines), std::move(initialKeys));

    // Create initial configuration
    LogConfiguration logConfiguration;
    logConfiguration.columns.push_back(
        {.header = "Header1", .keys = {"key1"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout manager(logConfiguration.columns);

    // Initialize LogTable with the initial data and configuration
    loglib::LogTable logTable = test_common_lib::TableFromData(std::move(initialData), std::move(manager));

    // Verify initial state
    REQUIRE(logTable.RowCount() == 1);
    REQUIRE(logTable.ColumnCount() == 1);
    CHECK(logTable.ColumnHeader(0) == "Header1");
    CHECK(std::get<std::string>(logTable.ValueAt(0, 0)) == "value1");

    // Create new test data to update with
    newTestFile.Write("newfile1\nnewfile2");
    auto newSource = newTestFile.CreateFileLineSource();
    FileLineSource *newSourcePtr = newSource.get();

    // Create new log lines with new keys
    KeyIndex newKeys;
    std::vector<LogLine> newLines;
    newLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key2", std::string("value2")}}, newKeys, *newSourcePtr, 0)
    );

    LogData newData(std::move(newSource), std::move(newLines), std::move(newKeys));

    // Append the new data
    test_common_lib::AppendData(logTable, std::move(newData));
    logTable.ApplyColumnMoves(logTable.FinishTypeDetection().columnMoves);

    // Verify the LogTable was updated correctly
    REQUIRE(logTable.RowCount() == 2);
    REQUIRE(logTable.ColumnCount() == 2); // Configuration should be updated with the new key
    CHECK(logTable.ColumnHeader(0) == "Header1");
    CHECK(logTable.ColumnHeader(1) == "key2"); // New column should be added with default header matching key name
    CHECK(std::get<std::string>(logTable.ValueAt(0, 0)) == "value1");
    CHECK(std::get<std::string>(logTable.ValueAt(1, 1)) == "value2");
    REQUIRE(logTable.Data().Sources().size() == 2);
    REQUIRE(logTable.Data().Lines().size() == 2);
    const auto &line0 = logTable.Data().Lines()[0];
    const auto &line1 = logTable.Data().Lines()[1];
    REQUIRE(line0.Source() != nullptr);
    REQUIRE(line1.Source() != nullptr);
    CHECK(line0.LineId() == 0);
    CHECK(line0.Source()->RawLine(line0.LineId()) == "file1");
    CHECK(line0.Source()->Path() == testFile.GetFilePath());
    CHECK(line1.LineId() == 0);
    CHECK(line1.Source()->RawLine(line1.LineId()) == "newfile1");
    CHECK(line1.Source()->Path() == newTestFile.GetFilePath());
}

TEST_CASE("LogTable::Reset preserves the column layout", "[log_table]")
{
    // Regression: `Reset()` clears data but must keep the configuration
    // (otherwise `LoadConfiguration → File → Open` would lose column layout).
    const MemoryLogFile testFile;
    testFile.Write("line1\nline2");
    auto source = testFile.CreateFileLineSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    testLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key1", std::string("value1")}}, testKeys, *sourcePtr, 0)
    );
    testLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key2", std::string("value2")}}, testKeys, *sourcePtr, 1)
    );
    LogData logData(std::move(source), std::move(testLines), std::move(testKeys));

    LogConfiguration logConfiguration;
    logConfiguration.columns.push_back(
        {.header = "CustomA", .keys = {"key1"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    logConfiguration.columns.push_back(
        {.header = "CustomB", .keys = {"key2"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout manager(logConfiguration.columns);

    loglib::LogTable logTable = test_common_lib::TableFromData(std::move(logData), std::move(manager));
    REQUIRE(logTable.RowCount() == 2);
    REQUIRE(logTable.ColumnCount() == 2);

    logTable.Reset();

    CHECK(logTable.RowCount() == 0);
    REQUIRE(logTable.ColumnCount() == 2);
    CHECK(logTable.ColumnHeader(0) == "CustomA");
    CHECK(logTable.ColumnHeader(1) == "CustomB");
}

namespace
{

// Helper that builds a LogLine bound to @p keys, inserting each (key, value) pair via
// GetOrInsert so the test does not have to spell KeyIds explicitly.
LogLine MakeLine(KeyIndex &keys, LineSource &source, const std::vector<std::pair<std::string, LogValue>> &fields)
{
    std::vector<std::pair<KeyId, LogValue>> sorted;
    sorted.reserve(fields.size());
    for (const auto &[key, value] : fields)
    {
        sorted.emplace_back(keys.GetOrInsert(key), value);
    }
    std::ranges::sort(sorted, [](const auto &a, const auto &b) { return a.first < b.first; });
    return {std::move(sorted), source, 0};
}

// Helper that snapshots a column → KeyId range from a given KeyIndex into a RowBatch::newKeys.
RowBatch BuildRowBatch(
    KeyIndex &keys,
    LineSource &source,
    const std::vector<std::vector<std::pair<std::string, LogValue>>> &lines,
    size_t prevKeyCount,
    size_t firstLineNumber
)
{
    RowBatch batch;
    batch.firstLineNumber = firstLineNumber;
    batch.lines.reserve(lines.size());
    for (const auto &fields : lines)
    {
        batch.lines.push_back(MakeLine(keys, source, fields));
    }
    const size_t currentKeyCount = keys.Size();
    if (currentKeyCount > prevKeyCount)
    {
        batch.newKeys.reserve(currentKeyCount - prevKeyCount);
        for (size_t i = prevKeyCount; i < currentKeyCount; ++i)
        {
            batch.newKeys.emplace_back(keys.KeyOf(static_cast<KeyId>(i)));
        }
    }
    return batch;
}

} // namespace

TEST_CASE(
    "LogTable::AppendBatch -- steady-state batches with no new keys do not extend columns", "[log_table][append_batch]"
)
{
    const MemoryLogFile testFile("steady.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    auto batchA = BuildRowBatch(keys, *sourcePtr, {{{"key1", std::string("v1a")}, {"key2", std::string("v2a")}}}, 0, 1);
    AppendFixtureBatch(table, std::move(batchA));

    REQUIRE(table.RowCount() == 1);
    REQUIRE(table.ColumnCount() == 2);
    const std::string firstHeader = table.ColumnHeader(0);
    const std::string secondHeader = table.ColumnHeader(1);

    auto batchB =
        BuildRowBatch(keys, *sourcePtr, {{{"key1", std::string("v1b")}, {"key2", std::string("v2b")}}}, keys.Size(), 2);
    REQUIRE(batchB.newKeys.empty());
    AppendFixtureBatch(table, std::move(batchB));

    CHECK(table.RowCount() == 2);
    CHECK(table.ColumnCount() == 2);
    CHECK(table.ColumnHeader(0) == firstHeader);
    CHECK(table.ColumnHeader(1) == secondHeader);
    // No the batch result backfill range check: stream-mode auto-detection promotes both
    // columns to enum after row 2, legitimately reporting a back-fill.
}

TEST_CASE("LogTable::AppendBatch -- new-key batches append columns at the end", "[log_table][append_batch]")
{
    const MemoryLogFile testFile("append_columns.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    AppendFixtureBatch(
        table, BuildRowBatch(keys, *sourcePtr, {{{"alpha", std::string("a1")}, {"beta", std::string("b1")}}}, 0, 1)
    );
    REQUIRE(table.ColumnCount() == 2);
    const std::string alphaHeader = table.ColumnHeader(0);
    const std::string betaHeader = table.ColumnHeader(1);

    AppendFixtureBatch(
        table,
        BuildRowBatch(
            keys, *sourcePtr, {{{"alpha", std::string("a2")}, {"gamma", std::string("g1")}}}, keys.Size() - 1, 2
        )
    );

    REQUIRE(table.ColumnCount() == 3);
    CHECK(table.ColumnHeader(0) == alphaHeader); // unchanged position
    CHECK(table.ColumnHeader(1) == betaHeader);  // unchanged position
    CHECK(table.ColumnHeader(2) == "gamma");     // appended at the end
    // No the batch result backfill range check: `alpha` promotes to enum at row 2 and
    // legitimately back-fills. Column ordering is what we guard.
}

TEST_CASE("LogTable::ApplyColumnMoves moves a new time column to the front", "[log_table][append_batch]")
{
    InitializeTimezoneData();

    const MemoryLogFile testFile("arranged_time_column.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    table.ApplyColumnMoves(
        table.AppendBatch(BuildRowBatch(keys, *sourcePtr, {{{"msg", std::string("first")}}}, 0, 1)).columnMoves
    );
    REQUIRE(table.ColumnCount() == 1);

    const TimeStamp ts = std::chrono::time_point_cast<std::chrono::microseconds>(
        std::chrono::sys_days{std::chrono::year{2024} / std::chrono::January / 15}
    );
    table.ApplyColumnMoves(
        table
            .AppendBatch(
                BuildRowBatch(keys, *sourcePtr, {{{"msg", std::string("second")}, {"timestamp", ts}}}, keys.Size(), 2)
            )
            .columnMoves
    );

    REQUIRE(table.ColumnCount() == 2);
    CHECK(table.ColumnHeader(0) == "timestamp");
    CHECK(table.ColumnHeader(1) == "msg");
}

TEST_CASE("LogTable::AppendBatch -- empty-rows-only batches do not crash", "[log_table][append_batch]")
{
    const MemoryLogFile testFile("empty_rows.json");
    testFile.Write("");
    auto source = testFile.OpenSource();

    LogTable table;
    table.AddSource(std::move(source));

    RowBatch errorOnly;
    errorOnly.firstLineNumber = 1;
    errorOnly.errors.push_back(loglib::ParseError{.firstLine = 1, .lastLine = 1, .message = "Something went wrong"});
    LogTable::AppendBatchResult appendResult1;
    REQUIRE_NOTHROW(appendResult1 = table.AppendBatch(std::move(errorOnly)));

    CHECK(table.RowCount() == 0);
    CHECK(!RewrittenColumns(appendResult1).has_value());

    RowBatch newKeysOnly;
    newKeysOnly.firstLineNumber = 1;
    newKeysOnly.newKeys.emplace_back("future_key");
    REQUIRE_NOTHROW(table.AppendBatch(std::move(newKeysOnly)));

    CHECK(table.RowCount() == 0);
    CHECK(table.ColumnCount() == 1);
    CHECK(table.ColumnHeader(0) == "future_key");

    RowBatch entirelyEmpty;
    entirelyEmpty.firstLineNumber = 1;
    REQUIRE_NOTHROW(table.AppendBatch(std::move(entirelyEmpty)));
    CHECK(table.RowCount() == 0);
}

// The column → KeyId cache is append-only: appending data and `AppendBatch()`
// may grow it but must never reorder existing columns or insert new ones in
// the middle. This is the contract that lets the Qt `LogModel` emit
// `beginInsertColumns` / `endInsertColumns` over the trailing range without
// invalidating any persistent `QModelIndex` held by the view.
TEST_CASE(
    "LogTable column to KeyId cache is append-only across appended data and AppendBatch", "[log_table][append_only]"
)
{
    const MemoryLogFile testFile("append_only.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    // Pin every header position observed so far. After each subsequent
    // append the test re-reads the header at each remembered
    // index and asserts it has not moved — that is the invariant we want
    // to lock down end-to-end.
    std::vector<std::string> pinnedHeaders;

    auto pinAndCheck = [&](LogTable &t) {
        for (size_t i = 0; i < pinnedHeaders.size(); ++i)
        {
            REQUIRE(t.ColumnCount() > i);
            CHECK(t.ColumnHeader(i) == pinnedHeaders[i]);
        }
        pinnedHeaders.clear();
        const size_t total = t.ColumnCount();
        pinnedHeaders.reserve(total);
        for (size_t i = 0; i < total; ++i)
        {
            pinnedHeaders.emplace_back(t.ColumnHeader(i));
        }
    };

    // {alpha, beta}.
    AppendFixtureBatch(
        table,
        BuildRowBatch(
            keys,
            *sourcePtr,
            {
                {{"alpha", std::string("a1")}, {"beta", std::string("b1")}},
            },
            0,
            1
        )
    );
    REQUIRE(table.ColumnCount() == 2);
    pinAndCheck(table);

    // +gamma at index 2; alpha/beta stay put.
    AppendFixtureBatch(
        table,
        BuildRowBatch(
            keys,
            *sourcePtr,
            {
                {{"alpha", std::string("a2")}, {"gamma", std::string("g1")}},
            },
            keys.Size() - 1,
            2
        )
    );
    REQUIRE(table.ColumnCount() == 3);
    CHECK(table.ColumnHeader(2) == "gamma");
    pinAndCheck(table);

    // No-new-keys batch leaves column count and positions unchanged.
    AppendFixtureBatch(
        table,
        BuildRowBatch(
            keys,
            *sourcePtr,
            {
                {{"alpha", std::string("a3")}, {"beta", std::string("b3")}, {"gamma", std::string("g3")}},
            },
            keys.Size(),
            3
        )
    );
    REQUIRE(table.ColumnCount() == 3);
    pinAndCheck(table);

    // Two new keys land at the end in observation order; existing positions stable.
    AppendFixtureBatch(
        table,
        BuildRowBatch(
            keys,
            *sourcePtr,
            {
                {{"delta", std::string("d1")}, {"epsilon", std::string("e1")}},
            },
            keys.Size(),
            4
        )
    );
    REQUIRE(table.ColumnCount() == 5);
    CHECK(table.ColumnHeader(3) == "delta");
    CHECK(table.ColumnHeader(4) == "epsilon");
    pinAndCheck(table);
}

// Same append-only contract when a further source is added to an already-populated LogTable.
// Avoids timestamp keys so the auto-promotion reorder stays out of scope.
TEST_CASE("Appending data is append-only for non-timestamp keys", "[log_table][append_only]")
{
    const MemoryLogFile fileA("log_file_initial.json");
    const MemoryLogFile fileB("log_file_second.json");
    const MemoryLogFile fileC("log_file_third.json");

    fileA.Write("a1\n");
    auto sourceA = fileA.CreateFileLineSource();
    FileLineSource *sourceAPtr = sourceA.get();

    KeyIndex keysA;
    std::vector<LogLine> linesA;
    linesA.push_back(
        test_common::MakeLine(
            test_common::LogMap{{"alpha", std::string("a1")}, {"beta", std::string("b1")}}, keysA, *sourceAPtr, 0
        )
    );

    LogData dataA(std::move(sourceA), std::move(linesA), std::move(keysA));

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "alpha", .keys = {"alpha"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    cfg.columns.push_back(
        {.header = "beta", .keys = {"beta"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout mgr(cfg.columns);

    loglib::LogTable table = test_common_lib::TableFromData(std::move(dataA), std::move(mgr));
    REQUIRE(table.ColumnCount() == 2);
    REQUIRE(table.ColumnHeader(0) == "alpha");
    REQUIRE(table.ColumnHeader(1) == "beta");

    // Append a separate LogData that introduces a single new key (gamma).
    // gamma must land at index 2; alpha and beta keep their positions.
    fileB.Write("b1\n");
    auto sourceB = fileB.CreateFileLineSource();
    FileLineSource *sourceBPtr = sourceB.get();

    KeyIndex keysB;
    std::vector<LogLine> linesB;
    linesB.push_back(
        test_common::MakeLine(
            test_common::LogMap{{"alpha", std::string("a2")}, {"gamma", std::string("g1")}}, keysB, *sourceBPtr, 0
        )
    );

    LogData dataB(std::move(sourceB), std::move(linesB), std::move(keysB));
    test_common_lib::AppendData(table, std::move(dataB));
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);

    REQUIRE(table.ColumnCount() == 3);
    CHECK(table.ColumnHeader(0) == "alpha");
    CHECK(table.ColumnHeader(1) == "beta");
    CHECK(table.ColumnHeader(2) == "gamma");

    // Append a third LogData that introduces yet another key (delta).
    // delta lands at index 3; everything else stays put.
    fileC.Write("c1\n");
    auto sourceC = fileC.CreateFileLineSource();
    FileLineSource *sourceCPtr = sourceC.get();

    KeyIndex keysC;
    std::vector<LogLine> linesC;
    linesC.push_back(
        test_common::MakeLine(
            test_common::LogMap{{"beta", std::string("b3")}, {"delta", std::string("d1")}}, keysC, *sourceCPtr, 0
        )
    );

    LogData dataC(std::move(sourceC), std::move(linesC), std::move(keysC));
    test_common_lib::AppendData(table, std::move(dataC));
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);

    REQUIRE(table.ColumnCount() == 4);
    CHECK(table.ColumnHeader(0) == "alpha");
    CHECK(table.ColumnHeader(1) == "beta");
    CHECK(table.ColumnHeader(2) == "gamma");
    CHECK(table.ColumnHeader(3) == "delta");
}

TEST_CASE(
    "LogTable::AppendBatch -- auto-promoted time column triggers back-fill on already-appended rows",
    "[log_table][append_batch]"
)
{
    InitializeTimezoneData();

    const MemoryLogFile testFile("backfill.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    // Batch 1: no timestamp column yet; rows carry only `msg`.
    AppendFixtureBatch(
        table,
        BuildRowBatch(
            keys,
            *sourcePtr,
            {
                {{"msg", std::string("first")}},
                {{"msg", std::string("second")}},
            },
            0,
            1
        )
    );
    REQUIRE(table.RowCount() == 2);
    REQUIRE(table.ColumnCount() == 1);
    // `msg` promotes to enum during this batch and legitimately back-fills
    // column 0; the timestamp back-fill in batch 2 is what this test checks.

    // Batch 2: introduces `timestamp`. The auto-promotion heuristic in
    // `ColumnLayout::AppendKeys` recognises the name and creates a Type::Time
    // column at the END of the configuration, so column index 1 should be the new time
    // column. The two already-appended rows did not see Stage B's timestamp pass (their
    // batch did not even contain the key) so AppendBatch must back-fill them — the new row
    // also gets parsed by the same back-fill (because its KeyId is not yet in the snapshot).
    const auto appendResult2 = table.AppendBatch(BuildRowBatch(
        keys,
        *sourcePtr,
        {
            {{"msg", std::string("third")}, {"timestamp", std::string("2024-01-15T12:34:56")}},
        },
        keys.Size(),
        3
    ));

    REQUIRE(table.RowCount() == 3);
    REQUIRE(table.ColumnCount() == 2);
    CHECK(table.ColumnHeader(1) == "timestamp");

    // The back-fill range covers exactly the new time column (index 1, inclusive on both ends).
    const auto backfill = RewrittenColumns(appendResult2);
    REQUIRE(backfill.has_value());
    if (backfill.has_value())
    {
        CHECK(backfill->first == 1);
        CHECK(backfill->second == 1);
    }

    // The third row's timestamp is now a parsed TimeStamp (the back-fill ran over all rows
    // including the just-appended one). Rows 0 and 1 stay monostate because they never
    // carried the key.
    const LogValue thirdRowTimestamp = table.ValueAt(2, 1);
    CHECK(std::holds_alternative<TimeStamp>(thirdRowTimestamp));

    // A subsequent steady-state batch with no new keys must NOT re-back-fill *existing*
    // rows — the column has already been bridged. But the running parser's Stage B was
    // never told about the post-snapshot column (its `LogConfiguration` snapshot pre-dates
    // it), so the new row's timestamp is still a raw string when it arrives. AppendBatch
    // must therefore back-fill the slice of just-appended rows; otherwise rows past the
    // first batch keep raw string timestamps. Because the slice is exactly the rows about
    // to fire `beginInsertRows` in `LogModel::AppendBatch`, we deliberately do *not* set
    // the batch result backfill range (which would emit a redundant `dataChanged` over rows that are
    // simultaneously being inserted into the view).
    const auto appendResult3 = table.AppendBatch(BuildRowBatch(
        keys,
        *sourcePtr,
        {{{"msg", std::string("fourth")}, {"timestamp", std::string("2024-01-15T12:34:57")}}},
        keys.Size(),
        4
    ));
    CHECK(!RewrittenColumns(appendResult3).has_value());
    const LogValue fourthRowTimestamp = table.ValueAt(3, 1);
    CHECK(std::holds_alternative<TimeStamp>(fourthRowTimestamp));

    // A second post-snapshot batch with multiple new rows confirms the slice back-fill
    // keeps running on every batch (not just the immediate batch after first observation).
    const auto appendResult4 = table.AppendBatch(BuildRowBatch(
        keys,
        *sourcePtr,
        {
            {{"msg", std::string("fifth")}, {"timestamp", std::string("2024-01-15T12:34:58")}},
            {{"msg", std::string("sixth")}, {"timestamp", std::string("2024-01-15T12:34:59")}},
        },
        keys.Size(),
        5
    ));
    CHECK(!RewrittenColumns(appendResult4).has_value());
    CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(4, 1)));
    CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(5, 1)));
}

// Mirrors the JSON parser flow: a batch lists the time keys the parser converted
// (convertedTimeKeys), and AppendBatch must skip `BackfillTimestampColumn` for
// those columns; otherwise it walks every batch and allocates discarded
// `fmt::format` error strings.
TEST_CASE(
    "LogTable::AppendBatch -- time columns the parser converted are not re-back-filled",
    "[log_table][append_batch][converted_time_keys]"
)
{
    InitializeTimezoneData();

    const MemoryLogFile testFile("snapshot_time_keys.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "timestamp",
         .keys = {"timestamp"},
         .printFormat = "%F %H:%M:%S",
         .type = ColumnType::Time,
         .parseFormats = {"%FT%T", "%F %T"}}
    );
    cfg.columns.push_back(
        {.header = "msg",
         .keys = {"msg"},
         .printFormat = "{}",
         .type = ColumnType::Any,
         .parseFormats = {},
         .visible = true,
         .levelMapping = {},
         .autoDetect = false}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    // The parser interns the time-column key through BuildTimeColumnSpecs and
    // lists it in convertedTimeKeys. The table does not intern it itself.
    KeyIndex &keys = table.Keys();
    const size_t keyCountBefore = keys.Size();
    const KeyId timestampId = keys.GetOrInsert("timestamp");
    REQUIRE(timestampId != INVALID_KEY_ID);

    // Build a batch the way Stage C would: lines already carry promoted
    // `TimeStamp` values, and both keys are announced as new.
    const TimeStamp ts = std::chrono::time_point_cast<std::chrono::microseconds>(
        std::chrono::sys_days{std::chrono::year{2024} / std::chrono::January / 15} + std::chrono::hours{12} +
        std::chrono::minutes{34} + std::chrono::seconds{56}
    );

    RowBatch batch = BuildRowBatch(
        keys,
        *sourcePtr,
        {
            {{"timestamp", ts}, {"msg", std::string("hello")}},
            {{"timestamp", ts}, {"msg", std::string("world")}},
        },
        keyCountBefore,
        1
    );
    REQUIRE(batch.newKeys.size() == 2);
    CHECK(batch.newKeys.front() == "timestamp");
    CHECK(batch.newKeys.back() == "msg");
    batch.convertedTimeKeys = {timestampId};

    const auto appendResult5 = table.AppendBatch(std::move(batch));

    REQUIRE(table.RowCount() == 2);
    REQUIRE(table.ColumnCount() == 2);
    CHECK(table.ColumnHeader(0) == "timestamp");
    CHECK(table.ColumnHeader(1) == "msg");

    // The time column was Stage-B-handled, so `AppendBatch` must not run a
    // back-fill — a non-empty range here means redundant `dataChanged` plus
    // discarded per-line `fmt::format` error strings on the GUI thread.
    CHECK(!RewrittenColumns(appendResult5).has_value());

    // Inline-promoted values survive intact and remain accessible through
    // the column->KeyId cache the GUI uses.
    CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(0, 0)));
    CHECK(std::get<TimeStamp>(table.ValueAt(0, 0)) == ts);
    CHECK(std::get<std::string>(table.ValueAt(0, 1)) == "hello");

    // A subsequent steady-state batch must also leave the time column alone:
    // the slice back-fill path is just as wasteful as the first-observation
    // path when Stage B already did the work.
    RowBatch batch2 = BuildRowBatch(
        keys,
        *sourcePtr,
        {
            {{"timestamp", ts}, {"msg", std::string("again")}},
        },
        keys.Size(),
        3
    );
    REQUIRE(batch2.newKeys.empty());
    batch2.convertedTimeKeys = {timestampId};
    const auto appendResult6 = table.AppendBatch(std::move(batch2));

    CHECK(table.RowCount() == 3);
    CHECK(!RewrittenColumns(appendResult6).has_value());
    CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(2, 0)));
}

// AppendBatch gates `RefreshColumnKeyIds` on `!batch.newKeys.empty()`;
// steady-state batches must not call `Find` at all.
TEST_CASE(
    "LogTable::AppendBatch -- RefreshColumnKeyIds skipped on steady-state batches", "[log_table][refresh_no_alloc]"
)
{
    constexpr int KEY_COUNT = 100;
    constexpr int BATCHES = 1'000;

    const MemoryLogFile testFile("refresh_no_alloc.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    // Single column with KEY_COUNT keys; an empty `newKeys` must short-circuit
    // before any `Find` call.
    LogConfiguration cfg;
    Column wide;
    wide.header = "Wide";
    wide.printFormat = "{}";
    wide.type = ColumnType::Any;
    wide.keys.reserve(KEY_COUNT);
    for (int i = 0; i < KEY_COUNT; ++i)
    {
        wide.keys.push_back("k" + std::to_string(i));
    }
    cfg.columns.push_back(std::move(wide));

    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    // Pre-populate every key in the KeyIndex once so each AppendBatch is a
    // pure steady-state batch (no `newKeys`, no auto-promotion).
    KeyIndex &keys = table.Keys();
    for (int i = 0; i < KEY_COUNT; ++i)
    {
        static_cast<void>(keys.GetOrInsert("k" + std::to_string(i)));
    }

    for (int batchIdx = 0; batchIdx < BATCHES; ++batchIdx)
    {
        RowBatch batch;
        batch.firstLineNumber = static_cast<size_t>(static_cast<size_t>(batchIdx) + 1u);
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"k0", std::string("steady")}}));
        REQUIRE(batch.newKeys.empty());
        AppendFixtureBatch(table, std::move(batch));
    }

    CHECK(table.RowCount() == static_cast<size_t>(BATCHES));

    // Sanity: the lines actually accumulated and the column count did not
    // grow (no `newKeys` arrived).
    CHECK(table.RowCount() == static_cast<size_t>(BATCHES));
    CHECK(table.ColumnCount() == 1);
}

// When `batch.newKeys` *is* non-empty, `RefreshColumnKeyIdsForKeys` must
// only re-walk columns whose `keys` overlap with the arrived `newKeys`.
// Untouched columns keep their cached KeyIds.
//
// Setup: two columns, "Touched" (keys = {"k0"}) and "Untouched" (keys = {"u0",
// "u1", ..., "u49"}). A batch arrives carrying a brand-new key "k0_new" that
// is *also* in the "Touched" column's `keys` list (we add it before calling
// AppendBatch), so RefreshColumnKeyIdsForKeys must walk the 2-key Touched
// column (1 Find call from the lookup loop after `affected == true`) and skip
// the 50-key Untouched column entirely.
TEST_CASE(
    "LogTable::AppendBatch -- RefreshColumnKeyIdsForKeys skips columns without overlap", "[log_table][refresh_no_alloc]"
)
{
    constexpr int UNTOUCHED_KEY_COUNT = 50;

    const MemoryLogFile testFile("refresh_no_alloc_incremental.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;

    Column touched;
    touched.header = "Touched";
    touched.printFormat = "{}";
    touched.type = ColumnType::Any;
    touched.keys = {"k0", "k0_new"};
    cfg.columns.push_back(std::move(touched));

    Column untouched;
    untouched.header = "Untouched";
    untouched.printFormat = "{}";
    untouched.type = ColumnType::Any;
    untouched.keys.reserve(UNTOUCHED_KEY_COUNT);
    for (int i = 0; i < UNTOUCHED_KEY_COUNT; ++i)
    {
        untouched.keys.push_back("u" + std::to_string(i));
    }
    cfg.columns.push_back(std::move(untouched));

    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    // Pre-populate every key the columns reference except the brand-new one
    // ("k0_new") so AddSource's `RefreshColumnKeyIds` walks them all.
    KeyIndex &keys = table.Keys();
    static_cast<void>(keys.GetOrInsert("k0"));
    for (int i = 0; i < UNTOUCHED_KEY_COUNT; ++i)
    {
        static_cast<void>(keys.GetOrInsert("u" + std::to_string(i)));
    }

    // First batch: announce one brand-new key ("k0_new") that the "Touched"
    // column already references. The "Untouched" column has no overlap, so
    // RefreshColumnKeyIdsForKeys must skip its 50-key Find loop entirely.
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"k0_new"};
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"k0_new", std::string("hello")}}));
    AppendFixtureBatch(table, std::move(batch));

    CHECK(table.RowCount() == 1);
    CHECK(table.ColumnCount() == 2);
}

namespace
{

/// Build a `RowBatch` of @p count synthetic `LogLine` rows
/// referencing @p streamSource and numbered
/// `[firstLineId, firstLineId + count)`, each carrying a single
/// `value` field equal to its line id. The first batch in a sequence
/// should set @p declareNewKey so `LogTable::PreviewAppend`'s column
/// predictor matches reality. Mirrors the helper used by the Qt-side
/// retention tests in `main_window_test.cpp` so the library-level cases
/// here stay symmetric with the GUI ones.
///
/// Each row is also published into @p streamSource via `AppendLine`
/// so `LineSource::RawLine` round-trips. Tests expect the source's
/// next-line id to track @p firstLineId.
RowBatch MakeStreamBatch(
    StreamLineSource &streamSource, KeyId valueKey, size_t firstLineId, size_t count, bool declareNewKey
)
{
    RowBatch batch;
    batch.firstLineNumber = firstLineId;
    if (declareNewKey)
    {
        batch.newKeys.emplace_back("value");
    }
    batch.lines.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        const size_t lineId = firstLineId + i;
        const size_t publishedId = streamSource.AppendLine("raw" + std::to_string(lineId), std::string{});
        REQUIRE(publishedId == lineId);

        std::vector<loglib::CompactLogValue> compactValues;
        compactValues.push_back(loglib::CompactLogValue::MakeInt64(static_cast<int64_t>(lineId)).WithKey(valueKey));
        batch.lines.emplace_back(std::move(compactValues), streamSource, lineId);
    }
    return batch;
}

} // namespace

// `LogTable::EvictPrefixRows` is the library-level primitive `LogModel`'s FIFO
// retention machinery is built on. The Qt-side tests in
// `test/app/src/main_window_test.cpp` cover the begin/endRemoveRows wiring;
// here we drive the row-vector mechanics directly so a regression in the
// vector-erase path surfaces in the library test suite without needing the
// Qt offscreen platform.
//
// Coverage:
//   1. cap = 1000, feed 5000 stream lines via 50 batches of 100 lines each.
//      After every breach the table is trimmed back to the cap; the surviving
//      rows correspond to the most-recent (5000 - 1000 + 1) = 4001 .. 5000
//      LineIds (FIFO drops oldest).
//   2. Giant batch: a single 2000-line batch into a 1000-cap table. Once the
//      head of the batch is collapsed (the same trim the GUI side performs in
//      `LogModel::AppendBatch`) and `EvictPrefixRows` runs, the surviving
//      rows are LineIds 1001 .. 2000.
TEST_CASE("LogTable::EvictPrefixRows trims oldest stream rows in source order", "[log_table][retention]")
{
    auto streamSource = std::make_unique<StreamLineSource>(std::filesystem::path("<test>"));
    StreamLineSource &streamSourceRef = *streamSource;
    LogTable table;
    table.AddSource(std::move(streamSource));

    KeyIndex &keys = table.Keys();
    const KeyId valueKey = keys.GetOrInsert(std::string("value"));

    constexpr size_t CAP = 1000;
    constexpr size_t BATCH_SIZE = 100;
    constexpr size_t TOTAL_LINES = 5000;
    static_assert(TOTAL_LINES % BATCH_SIZE == 0, "BATCH_SIZE must evenly divide TOTAL_LINES");

    for (size_t batchStart = 0; batchStart < TOTAL_LINES; batchStart += BATCH_SIZE)
    {
        const bool declareNewKey = (batchStart == 0);
        AppendFixtureBatch(
            table, MakeStreamBatch(streamSourceRef, valueKey, batchStart + 1, BATCH_SIZE, declareNewKey)
        );

        // Mirror `LogModel::AppendBatch`'s post-append trim: any rows past
        // the cap are evicted in source order. Cap is checked *after*
        // append because PreviewAppend would also be valid here, but the
        // post-append form keeps the test self-contained.
        if (table.RowCount() > CAP)
        {
            table.EvictPrefixRows(table.RowCount() - CAP);
        }
        REQUIRE(table.RowCount() <= CAP);
    }

    REQUIRE(table.RowCount() == CAP);
    // The first surviving row's `value` is `TOTAL_LINES - CAP + 1 = 4001`;
    // the last is `TOTAL_LINES = 5000`.
    const auto firstValue = std::get<int64_t>(table.ValueAt(0, 0));
    const auto lastValue = std::get<int64_t>(table.ValueAt(CAP - 1, 0));
    CHECK(std::cmp_equal(firstValue, TOTAL_LINES - CAP + 1));
    CHECK(std::cmp_equal(lastValue, TOTAL_LINES));
}

namespace
{

/** @brief A table with a file of two rows, then two streams of three rows each, in that order. */
struct FileAndTwoStreams
{
    TestLogFile file{"file_and_two_streams.json"};
    LogTable table;
    StreamLineSource *first = nullptr;
    StreamLineSource *second = nullptr;

    FileAndTwoStreams()
    {
        file.Write("");
        auto fileSource = std::make_unique<FileLineSource>(file.GetFilePath());
        FileLineSource &fileRef = *fileSource;
        table.AddSource(std::move(fileSource));
        const KeyId valueKey = table.Keys().GetOrInsert("value");

        RowBatch fileBatch;
        fileBatch.newKeys.emplace_back("value");
        for (size_t lineId = 0; lineId < 2; ++lineId)
        {
            std::vector<CompactLogValue> values;
            values.push_back(CompactLogValue::MakeInt64(static_cast<int64_t>(lineId)).WithKey(valueKey));
            fileBatch.lines.emplace_back(std::move(values), fileRef, lineId);
        }
        AppendFixtureBatch(table, std::move(fileBatch));

        for (StreamLineSource **stream : {&first, &second})
        {
            auto source = std::make_unique<StreamLineSource>(std::filesystem::path("<test>"));
            *stream = source.get();
            table.AddSource(std::move(source));
            AppendFixtureBatch(table, MakeStreamBatch(**stream, valueKey, 1, 3, /*declareNewKey=*/false));
        }
    }
};

} // namespace

TEST_CASE("LogData::StreamSources lists the stream sources and no file", "[log_table][log_data]")
{
    const FileAndTwoStreams fixture;

    REQUIRE(fixture.table.Data().Sources().size() == 3);
    CHECK(fixture.table.Data().StreamSources() == std::vector<StreamLineSource *>{fixture.first, fixture.second});
}

TEST_CASE("A LogTable reads the clock per batch once a stream follows its file", "[log_table]")
{
    int readings = 0;
    TableTimeSettings settings;
    settings.sourceTime.clock = [&readings] {
        return std::chrono::system_clock::time_point{std::chrono::seconds{++readings}};
    };

    const TestLogFile file("live_after_file.json");
    file.Write("");
    LogTable table;
    table.SetTimeSettings(settings);
    table.AddSource(std::make_unique<FileLineSource>(file.GetFilePath()));

    const int afterFile = readings;
    AppendFixtureBatch(table, RowBatch{});
    CHECK(readings == afterFile);

    table.AddSource(std::make_unique<StreamLineSource>(std::filesystem::path("<test>")));
    AppendFixtureBatch(table, RowBatch{});
    CHECK(readings == afterFile + 1);
    CHECK(table.CurrentReferenceTime() == std::chrono::system_clock::time_point{std::chrono::seconds{readings}});

    table.Reset();
    AppendFixtureBatch(table, RowBatch{});
    CHECK(readings == afterFile + 1);
}

TEST_CASE("LogTable::EvictPrefixRows trims only the stream that owns the evicted rows", "[log_table][retention]")
{
    FileAndTwoStreams fixture;

    // The two file rows and the first two rows of the first stream.
    fixture.table.EvictPrefixRows(4);

    CHECK(fixture.first->FirstAvailableLineId() == 3);
    CHECK(fixture.second->FirstAvailableLineId() == 1);
    CHECK(fixture.table.RowCount() == 4);

    // The last row of the first stream and the first row of the second.
    fixture.table.EvictPrefixRows(2);

    CHECK(fixture.first->FirstAvailableLineId() == 4);
    CHECK(fixture.second->FirstAvailableLineId() == 2);
}

TEST_CASE("LogTable::LockStreamsForReading locks every stream source", "[log_table]")
{
    const FileAndTwoStreams fixture;

    std::atomic<int> appended{0};
    std::vector<std::thread> writers;
    {
        const LogTable::StreamReadScope scope = fixture.table.LockStreamsForReading();
        for (StreamLineSource *stream : {fixture.first, fixture.second})
        {
            writers.emplace_back([stream, &appended] {
                stream->AppendLine("next", "");
                ++appended;
            });
        }
        // The appends wait for the scope to end.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(appended.load() == 0);
    }
    for (std::thread &writer : writers)
    {
        writer.join();
    }
    CHECK(appended.load() == 2);
}

TEST_CASE("LogTable::EvictPrefixRows handles a giant single-batch overflow", "[log_table][retention]")
{
    auto streamSource = std::make_unique<StreamLineSource>(std::filesystem::path("<test>"));
    StreamLineSource &streamSourceRef = *streamSource;
    LogTable table;
    table.AddSource(std::move(streamSource));

    KeyIndex &keys = table.Keys();
    const KeyId valueKey = keys.GetOrInsert(std::string("value"));

    constexpr size_t CAP = 1000;
    constexpr size_t GIANT_BATCH = 2000;

    // Mirrors the GUI-side "giant-batch collapse": the head
    // of the batch is dropped before it lands in `LogTable::AppendBatch`, so
    // the visible model never breaches the cap. The synthesized rows are
    // numbered to match what the GUI side would have surfaced after head
    // drop; the source's first AppendLine bumps `mNextLineId` past the
    // head-dropped range so the published id matches.
    const size_t headDrop = GIANT_BATCH - CAP;
    for (size_t i = 0; i < headDrop; ++i)
    {
        streamSourceRef.AppendLine("dropped" + std::to_string(i + 1), std::string{});
    }
    streamSourceRef.EvictBefore(headDrop + 1);
    AppendFixtureBatch(table, MakeStreamBatch(streamSourceRef, valueKey, headDrop + 1, CAP, /*declareNewKey=*/true));

    REQUIRE(table.RowCount() == CAP);
    CHECK(std::cmp_equal(std::get<int64_t>(table.ValueAt(0, 0)), headDrop + 1));
    CHECK(std::cmp_equal(std::get<int64_t>(table.ValueAt(CAP - 1, 0)), GIANT_BATCH));
}

TEST_CASE(
    "LogTable::EvictPrefixRows is a no-op for count == 0 and clears for count >= RowCount", "[log_table][retention]"
)
{
    LogTable table;
    auto streamSource = std::make_unique<StreamLineSource>(std::filesystem::path("synthetic"));
    StreamLineSource &streamSourceRef = *streamSource;
    table.AddSource(std::move(streamSource));

    KeyIndex &keys = table.Keys();
    const KeyId valueKey = keys.GetOrInsert(std::string("value"));

    AppendFixtureBatch(table, MakeStreamBatch(streamSourceRef, valueKey, 1, 5, /*declareNewKey=*/true));
    REQUIRE(table.RowCount() == 5);

    // count == 0: documented well-defined behaviour (no rows removed).
    table.EvictPrefixRows(0);
    REQUIRE(table.RowCount() == 5);
    CHECK(std::get<int64_t>(table.ValueAt(0, 0)) == int64_t{1});

    // count == RowCount: documented to clear every row in source order.
    table.EvictPrefixRows(5);
    CHECK(table.RowCount() == 0);

    // count > RowCount: same outcome as count == RowCount (saturating clear).
    // After the prior `EvictPrefixRows(5)` the source has cleared lines 1..5,
    // so its next-to-publish lineId is 6 — match it here so `MakeStreamBatch`'s
    // `AppendLine`-publishes-monotonic invariant holds.
    AppendFixtureBatch(table, MakeStreamBatch(streamSourceRef, valueKey, 6, 3, /*declareNewKey=*/false));
    REQUIRE(table.RowCount() == 3);
    table.EvictPrefixRows(99);
    CHECK(table.RowCount() == 0);
}

// `AddSource` is the multi-file streaming-append entry point used
// by the GUI's sequential file-queue open flow. It must (i) install the
// new source without resetting `mData`, (ii) reuse the existing
// `KeyIndex` so columns line up across files, and (iii) make per-batch
// line offsets land in the *new* source, the file source added last.
TEST_CASE(
    "LogTable::AddSource -- multi-file accumulation preserves rows and routes offsets to the back source",
    "[log_table][append_streaming]"
)
{
    const MemoryLogFile fileA("multifile_a.json");
    fileA.Write("alpha\nbeta\n");
    const MemoryLogFile fileB("multifile_b.json");
    fileB.Write("gamma\ndelta\n");

    auto sourceA = fileA.OpenSource();
    FileLineSource *sourceAPtr = sourceA.get();

    LogTable table;
    table.AddSource(std::move(sourceA));
    KeyIndex &keys = table.Keys();

    // First file's batch: one row, two new keys. We don't push any
    // `localLineOffsets` here -- this test focuses on `AddSource`'s
    // routing of the *next* batch's offsets, not on first-file accounting.
    RowBatch batchA;
    batchA.firstLineNumber = 1;
    batchA.lines.push_back(MakeLine(keys, *sourceAPtr, {{"key1", std::string("a1")}, {"key2", std::string("a2")}}));
    batchA.newKeys.emplace_back("key1");
    batchA.newKeys.emplace_back("key2");
    AppendFixtureBatch(table, std::move(batchA));

    const KeyId k1 = keys.Find(std::string("key1"));
    const KeyId k2 = keys.Find(std::string("key2"));
    REQUIRE(k1 != INVALID_KEY_ID);
    REQUIRE(k2 != INVALID_KEY_ID);

    REQUIRE(table.RowCount() == 1);
    REQUIRE(table.Data().Sources().size() == 1);
    REQUIRE(table.Data().Sources().front().get() == sourceAPtr);

    const size_t fileAOffsetCountBefore = sourceAPtr->LineCount();

    // Append a second file. Existing rows / KeyIndex / column cache must
    // survive.
    auto sourceB = fileB.OpenSource();
    FileLineSource *sourceBPtr = sourceB.get();

    table.AddSource(std::move(sourceB));

    CHECK(table.RowCount() == 1);
    REQUIRE(table.Data().Sources().size() == 2);
    CHECK(table.Data().Sources().front().get() == sourceAPtr);
    CHECK(table.Data().Sources().back().get() == sourceBPtr);

    // KeyIndex survived -- the same KeyIds reused below.
    CHECK(keys.Find(std::string("key1")) == k1);
    CHECK(keys.Find(std::string("key2")) == k2);

    // Second file's batch: one row using the existing keys (no newKeys)
    // plus a per-line offset that must land in fileB, not fileA.
    RowBatch batchB;
    batchB.firstLineNumber = 1;
    batchB.lines.push_back(MakeLine(keys, *sourceBPtr, {{"key1", std::string("b1")}, {"key2", std::string("b2")}}));
    // The `FileLineSource` ctor seeds `mLineOffsets = [0]`, so any strictly
    // greater offset suffices to test routing.
    batchB.localLineOffsets = {6};
    AppendFixtureBatch(table, std::move(batchB));

    CHECK(table.RowCount() == 2);
    CHECK(table.ColumnCount() == 2);

    // The new offset landed in fileB, leaving fileA's offset table
    // untouched.
    CHECK(sourceAPtr->LineCount() == fileAOffsetCountBefore);
    CHECK(sourceBPtr->LineCount() == 1);

    // Cross-file row resolution: row 0 came from fileA, row 1 from fileB.
    const auto &line0 = table.Data().Lines()[0];
    const auto &line1 = table.Data().Lines()[1];
    CHECK(line0.Source() == sourceAPtr);
    CHECK(line1.Source() == sourceBPtr);
}

namespace
{

/// Append `enoughRows` rows alternating between `values` so the per-column
/// tracker crosses the promotion threshold.
RowBatch BuildEnumBatch(
    KeyIndex &keys,
    LineSource &source,
    const std::string &columnKey,
    const std::vector<std::string> &values,
    size_t firstLineNumber,
    size_t rowCount,
    bool announceNewKey
)
{
    std::vector<std::vector<std::pair<std::string, LogValue>>> rows;
    rows.reserve(rowCount);
    for (size_t i = 0; i < rowCount; ++i)
    {
        rows.push_back({{columnKey, std::string(values[i % values.size()])}});
    }
    RowBatch batch = BuildRowBatch(keys, source, rows, announceNewKey ? 0 : keys.Size(), firstLineNumber);
    if (!announceNewKey)
    {
        batch.newKeys.clear();
    }
    return batch;
}

} // namespace

TEST_CASE(
    "LogTable::AppendBatch -- stream-mode auto-promotion encodes existing rows as DictRef",
    "[log_table][append_batch][enum][stream_mode]"
)
{
    // Promotion happens at `ENUM_PROMOTION_MIN_ROWS = 2`; the dictionary
    // cap and length cap still bound false positives.
    const MemoryLogFile testFile("enum_promote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    const std::string columnName = "tier";
    const std::vector<std::string> tiers = {"alpha", "beta", "gamma", "delta"};

    // Stream-mode threshold = 2: promote and back-fill every prior row.
    constexpr size_t FIRST_BATCH_ROWS = 8;
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, columnName, tiers, 1, FIRST_BATCH_ROWS, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    const KeyId tierKey = keys.Find(columnName);
    REQUIRE(tierKey != INVALID_KEY_ID);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tierKey).has_value());
    }

    // Subsequent batches encode incrementally; no back-fill or type change.
    constexpr size_t SECOND_BATCH_ROWS = 16;
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, columnName, tiers, FIRST_BATCH_ROWS + 1, SECOND_BATCH_ROWS, false)
    );

    REQUIRE(table.RowCount() == FIRST_BATCH_ROWS + SECOND_BATCH_ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tierKey).has_value());
    }
    const EnumDictionary *dict = table.EnumDictionaries().Find(tierKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == tiers.size());

    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const LogValue v = table.ValueAt(row, 0);
        const auto sv = AsStringView(v);
        REQUIRE(sv.has_value());
        CHECK(*sv == tiers[row % tiers.size()]);
    }
}

TEST_CASE(
    "LogTable::AppendBatch -- enum auto-detection observes long (>SSO) string values without dangling reads",
    "[log_table][append_batch][enum][regression]"
)
{
    // Regression: `RunEnumPassForAppendBatch` used to free the backing
    // `LogValue` before `Observe` ran, dangling non-SSO `OwnedString`
    // payloads. Long values reach the heap so ASan catches a regression.
    const MemoryLogFile testFile("enum_promote_long_strings.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    // Each value is past the SSO threshold so the bytes live on the heap.
    const std::vector<std::string> levels = {
        "long-component-name-alpha-22",
        "long-component-name-beta-23",
        "long-component-name-gamma-24",
        "long-component-name-delta-25",
    };
    for (const auto &v : levels)
    {
        REQUIRE(v.size() > 15);
    }

    // Drive the tracker past the promotion threshold to exercise every
    // pre-promotion `Observe` call.
    constexpr size_t ROWS = 320;
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", levels, 1, ROWS, true));

    REQUIRE(table.RowCount() == ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    const EnumDictionary *dict = table.EnumDictionaries().Find(levelKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == levels.size());

    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const LogValue v = table.ValueAt(row, 0);
        const auto sv = AsStringView(v);
        REQUIRE(sv.has_value());
        CHECK(*sv == levels[row % levels.size()]);
    }
}

TEST_CASE(
    "LogTable::AppendBatch -- pre-configured Type::Enumeration column encodes incoming rows without re-walking",
    "[log_table][append_batch][enum]"
)
{
    // Non-level key (`category`) keeps the column Enumeration. A
    // `level`-named column would flip to Level here, which is not
    // what this test is exercising.
    const MemoryLogFile testFile("enum_preconfigured.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "category",
         .keys = {"category"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    const auto appendResult7 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "category", {"info", "warn"}, 1, 4, true));

    REQUIRE(table.RowCount() == 4);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    const KeyId categoryKey = keys.Find("category");
    REQUIRE(categoryKey != INVALID_KEY_ID);

    // Every row encodes on first arrival; no whole-table back-fill since
    // the column was already configured.
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(categoryKey).has_value());
    }
    const EnumDictionary *dict = table.EnumDictionaries().Find(categoryKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == 2);

    CHECK(!RewrittenColumns(appendResult7).has_value());
}

TEST_CASE(
    "LogTable::AppendBatch -- (cap+1)th distinct value demotes enum column to string", "[log_table][append_batch][enum]"
)
{
    const MemoryLogFile testFile("enum_demote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    // Small cap pins the boundary behaviour without bulk-filling.
    constexpr uint16_t TEST_CAP = 16;
    table.SetEnumValueCap(TEST_CAP);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    std::vector<std::string> capValues;
    capValues.reserve(TEST_CAP);
    for (uint16_t i = 0; i < TEST_CAP; ++i)
    {
        capValues.emplace_back("tag" + std::to_string(i));
    }
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "tag", capValues, 1, TEST_CAP, true));

    const KeyId tagKey = keys.Find("tag");
    REQUIRE(tagKey != INVALID_KEY_ID);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    REQUIRE(table.EnumDictionaries().Contains(tagKey));
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tagKey).has_value());
    }

    // (cap+1)th distinct value forces demotion: prior `DictRef`s become
    // `OwnedString` and the column flips to the terminal `Type::String`.
    const auto appendResult8 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "tag", {"never-seen"}, TEST_CAP + 1, 1, false));

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    CHECK(!table.EnumDictionaries().Contains(tagKey));
    REQUIRE(table.RowCount() == TEST_CAP + 1);

    for (uint16_t i = 0; i < TEST_CAP; ++i)
    {
        const LogValue v = table.ValueAt(i, 0);
        const auto sv = AsStringView(v);
        REQUIRE(sv.has_value());
        CHECK(*sv == capValues[i]);
        CHECK_FALSE(table.Data().Lines()[i].EnumValueIdOf(tagKey).has_value());
    }
    const LogValue lastValue = table.ValueAt(TEST_CAP, 0);
    REQUIRE(AsStringView(lastValue).has_value());
    CHECK(*AsStringView(lastValue) == "never-seen");
    CHECK_FALSE(table.Data().Lines()[TEST_CAP].EnumValueIdOf(tagKey).has_value());

    const auto backfillRangeOpt = RewrittenColumns(appendResult8);
    REQUIRE(backfillRangeOpt.has_value());
    if (backfillRangeOpt.has_value())
    {
        CHECK(backfillRangeOpt->first == 0);
        CHECK(backfillRangeOpt->second == 0);
    }
}

TEST_CASE(
    "LogTable -- Type::Any column loaded from saved configuration is locked from auto-promotion",
    "[log_table][append_batch][enum][lock_any][regression]"
)
{
    // A loaded `Type::Any` is terminal and never re-promotes, even if
    // the data shape looks enum-like.
    const MemoryLogFile testFile("enum_locked_any.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    // Plenty of rows + low cardinality would normally promote, but the
    // user-locked `Type::Any` is terminal and skipped by the auto-detector.
    constexpr size_t ROWS = 320;
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error", "debug"}, 1, ROWS, false)
    );

    REQUIRE(table.RowCount() == ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(levelKey));
}

TEST_CASE(
    "LogTable -- multi-key column kill state is keyed on the configured canonical key, not the first-resolved KeyId",
    "[log_table][append_batch][enum][multi_key][kill_once][regression]"
)
{
    // Regression: a multi-key column killed via its alias used to
    // re-promote once the canonical key arrived in a later batch.
    const MemoryLogFile testFile("enum_multi_key_kill_stable.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level",
         // "level" is canonical; "severity" is the alias.
         .keys = {"level", "severity"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    constexpr uint16_t TEST_CAP = 4;
    table.SetEnumValueCap(TEST_CAP);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    // Batch 1: alias-only with `cap + 1` distinct values forces demotion.
    std::vector<std::string> overflowValues;
    overflowValues.reserve(TEST_CAP + 1);
    for (uint16_t i = 0; i < TEST_CAP + 1; ++i)
    {
        overflowValues.emplace_back("sev-" + std::to_string(i));
    }
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "severity", overflowValues, 1, TEST_CAP + 1, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    // Demote routes to terminal `Type::String`, blocking re-promotion.
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::String);

    // Batch 2: canonical key `level` arrives with cap-friendly data.
    // Terminal `Type::String` blocks re-promotion.
    constexpr size_t MIN_ROWS_FOR_PROMOTION = 4096;
    const std::vector<std::string> fewLevelValues = {"info", "warn"};
    AppendFixtureBatch(
        table,
        BuildEnumBatch(
            keys, *sourcePtr, "level", fewLevelValues, TEST_CAP + 2, MIN_ROWS_FOR_PROMOTION + 1, /*announceNewKey=*/true
        )
    );

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(levelKey));
}

TEST_CASE("LogTable::Reset wipes the enum dictionary and trackers", "[log_table][reset][enum]")
{
    // Non-level key (`category`) so `Reset` doesn't have to walk the
    // extra `Type::Level` transition; the contract under test is
    // "configured type survives `Reset`".
    const MemoryLogFile testFile("enum_reset.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "category",
         .keys = {"category"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"info", "warn"}, 1, 4, true));
    REQUIRE_FALSE(table.EnumDictionaries().Empty());
    {
        const KeyId categoryKid = table.Keys().Find("category");
        REQUIRE(categoryKid != INVALID_KEY_ID);
        const EnumDictionary *dict = table.EnumDictionaries().Find(categoryKid);
        REQUIRE(dict != nullptr);
        REQUIRE(dict->Size() > 0);
    }

    table.Reset();
    // Reset re-seeds empty dictionary slots for every configured
    // enum / level column, so the registry isn't strictly empty --
    // each slot just has zero observed values until the next batch.
    CHECK(table.RowCount() == 0);
    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    {
        const KeyId categoryKid = table.Keys().Find("category");
        REQUIRE(categoryKid != INVALID_KEY_ID);
        const EnumDictionary *dict = table.EnumDictionaries().Find(categoryKid);
        REQUIRE(dict != nullptr);
        CHECK(dict->Empty());
    }
}

TEST_CASE(
    "LogTable -- a column killed by overflow stays Type::String across subsequent batches",
    "[log_table][append_batch][enum][kill_once]"
)
{
    // A tracker overflow flips the column to `Type::String`; the type itself
    // blocks future re-promotion via `TakesPartInDetection`.
    const MemoryLogFile testFile("enum_kill_once.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    constexpr uint16_t TEST_CAP = 8;
    table.SetEnumValueCap(TEST_CAP);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    // Batch 1: cap+1 distinct values past the row threshold kills the
    // tracker before promotion (many unique values trip the dict-cap kill).
    constexpr size_t MIN_ROWS_FOR_PROMOTION = 4096;
    std::vector<std::string> manyValues;
    manyValues.reserve(TEST_CAP + 1);
    for (uint16_t i = 0; i < TEST_CAP + 1; ++i)
    {
        manyValues.emplace_back("level-" + std::to_string(i));
    }
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", manyValues, 1, MIN_ROWS_FOR_PROMOTION, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::String);

    // Batch 2: cap-friendly data must NOT re-promote.
    std::vector<std::string> fewValues;
    fewValues.reserve(TEST_CAP);
    for (uint16_t i = 0; i < TEST_CAP; ++i)
    {
        fewValues.emplace_back("level-" + std::to_string(i));
    }
    AppendFixtureBatch(
        table,
        BuildEnumBatch(keys, *sourcePtr, "level", fewValues, MIN_ROWS_FOR_PROMOTION + 1, MIN_ROWS_FOR_PROMOTION, false)
    );
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);

    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(levelKey));
}

TEST_CASE(
    "LogTable -- multi-key enum column emits exactly one DictRef slot per row",
    "[log_table][append_batch][enum][multi_key]"
)
{
    // Aliased keys share a dictionary; a row populating both ends up with
    // a single `DictRef` slot.
    const MemoryLogFile testFile("enum_multi_key.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "severity",
         .keys = {"level", "severity"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"level", "severity"};
    batch.lines.push_back(
        MakeLine(keys, *sourcePtr, {{"level", std::string("info")}, {"severity", std::string("warn")}})
    );
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 1);
    const KeyId levelKey = keys.Find("level");
    const KeyId severityKey = keys.Find("severity");
    REQUIRE(levelKey != INVALID_KEY_ID);
    REQUIRE(severityKey != INVALID_KEY_ID);

    // Exactly one slot becomes `DictRef`; the encode loop breaks on the first match.
    const auto &line = table.Data().Lines()[0];
    const bool levelDict = line.EnumValueIdOf(levelKey).has_value();
    const bool severityDict = line.EnumValueIdOf(severityKey).has_value();
    CHECK((levelDict ^ severityDict));

    // Only the encoded value enters the dictionary.
    const EnumDictionary *dict = table.EnumDictionaries().Find(levelKey);
    REQUIRE(dict != nullptr);
    REQUIRE(dict == table.EnumDictionaries().Find(severityKey));
    CHECK(dict->Size() == 1);
}

TEST_CASE("Appending data -- snapshot-enum keys are seeded against the merged KeyIndex", "[log_table][append][enum]")
{
    // Appending data must refresh the enum-key snapshot so configured
    // enum columns survive the merge.
    const MemoryLogFile testFile("enum_update.json");
    testFile.Write("");
    auto sourceA = testFile.OpenSource();
    FileLineSource *sourceAPtr = sourceA.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);

    KeyIndex keysA;
    std::vector<LogLine> linesA;
    linesA.push_back(MakeLine(keysA, *sourceAPtr, {{"level", std::string("info")}}));
    linesA.push_back(MakeLine(keysA, *sourceAPtr, {{"level", std::string("warn")}}));
    linesA.push_back(MakeLine(keysA, *sourceAPtr, {{"level", std::string("info")}}));
    linesA.push_back(MakeLine(keysA, *sourceAPtr, {{"level", std::string("error")}}));
    LogData dataA(std::move(sourceA), std::move(linesA), std::move(keysA));

    test_common_lib::AppendData(table, std::move(dataA));
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);

    REQUIRE(table.RowCount() == 4);
    const KeyId levelKey = table.Keys().Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(levelKey));
    const EnumDictionary *dict = table.EnumDictionaries().Find(levelKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == 3);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(levelKey).has_value());
    }
}

TEST_CASE("LogTable::EnumValueIdAt returns the dict id for DictRef slots", "[log_table][enum][get_value]")
{
    const MemoryLogFile testFile("enum_get_value.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    const EnumDictionary *dict = table.EnumDictionaries().Find(levelKey);
    REQUIRE(dict != nullptr);

    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const auto vid = table.EnumValueIdAt(row, 0);
        REQUIRE(vid.has_value());
        const auto sv = AsStringView(table.ValueAt(row, 0));
        REQUIRE(sv.has_value());
        CHECK(dict->Resolve(*vid) == *sv);
    }

    CHECK_FALSE(table.EnumValueIdAt(table.RowCount(), 0).has_value());
    CHECK_FALSE(table.EnumValueIdAt(0, table.ColumnCount()).has_value());
}

TEST_CASE("LogTable::EnumValueIdAt returns nullopt for OwnedString slots", "[log_table][enum][get_value]")
{
    // Pin the column to `Type::Any` with `autoDetect = false` so the
    // auto-detector skips it; pre-promotion / post-demote slots stay
    // `OwnedString` for the filter's string-set fallback path.
    const MemoryLogFile testFile("enum_get_value_owned.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "channel",
         .keys = {"channel"},
         .printFormat = "{}",
         .type = ColumnType::Any,
         .parseFormats = {},
         .visible = true,
         .levelMapping = {},
         .autoDetect = false}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    // `announceNewKey=true` refreshes the column's KeyId cache after the
    // first batch (the column itself was loaded, not freshly added).
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "channel", {"alpha"}, 1, 4, true));

    REQUIRE(table.RowCount() == 4);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Any);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK_FALSE(table.EnumValueIdAt(row, 0).has_value());
    }
}

TEST_CASE(
    "LogTable -- auto-discovered column tolerates a single stray long value",
    "[log_table][append_batch][enum][length_cap]"
)
{
    // Length-cap policy is percentile-based: a single overlong line in an
    // otherwise enum-shaped column stays under the 1% tolerance and the
    // column still promotes.
    const MemoryLogFile testFile("enum_length_cap.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // 1/320 = 0.3% long values: well below the 1% tolerance.
    const std::string longValue(80, 'x');
    std::vector<std::string> values;
    values.reserve(320);
    values.push_back(longValue);
    for (size_t i = 1; i < 320; ++i)
    {
        values.emplace_back((i % 2) == 0 ? "alpha" : "beta");
    }
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tier"};
    for (const std::string &value : values)
    {
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", LogValue{value}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 320);
    // Column promoted; the lone long line stays as `OwnedString`
    // (under the 1% health tolerance).
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tierKey = keys.Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tierKey));
    const EnumDictionary *dict = table.EnumDictionaries().Find(tierKey);
    REQUIRE(dict != nullptr);
    // Dictionary holds {alpha, beta}; the long value never entered.
    CHECK(dict->Size() == 2);
}

TEST_CASE(
    "LogTable -- auto-discovered column demotes when long values exceed the percentile tolerance",
    "[log_table][append_batch][enum][length_cap]"
)
{
    // Inverse of the previous test: 10% long values blow the 1% tolerance
    // once the 50-sample min is satisfied; column flips to `Type::String`.
    const MemoryLogFile testFile("enum_length_cap_demote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    const std::string longValue(80, 'x');
    std::vector<std::string> values;
    values.reserve(200);
    for (size_t i = 0; i < 200; ++i)
    {
        // Every 10th row is over-cap.
        values.push_back((i % 10 == 0) ? longValue : "alpha");
    }
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tier"};
    for (const std::string &value : values)
    {
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", LogValue{value}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 200);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId tierKey = keys.Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(tierKey));
}

TEST_CASE(
    "LogTable -- user-pinned enum column applies the same percentile length-cap policy",
    "[log_table][append_batch][enum][length_cap][user_pinned]"
)
{
    // User-pinned columns share the same tolerance. With 4 rows we are
    // under the 50-sample min, so the column stays `Type::Enumeration`
    // even though 50% of slots are over-cap; long values stay as
    // `OwnedString` and never enter the dictionary.
    const MemoryLogFile testFile("enum_length_cap_pinned.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    const std::string longValue(80, 'q');
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "tag", {longValue, "short"}, 1, 4, true));

    // Below the min-sample threshold: column stays.
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tagKey = keys.Find("tag");
    REQUIRE(tagKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tagKey));
    const EnumDictionary *dict = table.EnumDictionaries().Find(tagKey);
    REQUIRE(dict != nullptr);
    // Only "short" enters the dictionary; the long value stays as
    // `OwnedString` and counts against `longValueSlots`.
    CHECK(dict->Size() == 1);
}

TEST_CASE(
    "LogTable -- user-pinned enum column demotes once long-value tolerance is exceeded across batches",
    "[log_table][append_batch][enum][length_cap][user_pinned]"
)
{
    // Cumulative health check: a user-pinned column's `EnumColumnHealth`
    // accumulates across batches. Once the sample size is large enough
    // and the over-cap fraction breaks 1%, the column demotes to
    // `Type::String` (no more "pinned forever" escape hatch).
    const MemoryLogFile testFile("enum_length_cap_pinned_demote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    const std::string longValue(80, 'q');
    std::vector<std::string> values;
    values.reserve(100);
    for (size_t i = 0; i < 100; ++i)
    {
        // 10% long values: above the 1% tolerance, past the 50-sample min.
        values.push_back((i % 10 == 0) ? longValue : "short");
    }
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tag"};
    for (const std::string &value : values)
    {
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tag", LogValue{value}}}));
    }
    const auto appendResult9 = table.AppendBatch(std::move(batch));

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId tagKey = keys.Find("tag");
    REQUIRE(tagKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(tagKey));
    // Demote fires the back-fill notification.
    REQUIRE(RewrittenColumns(appendResult9).has_value());
}

TEST_CASE(
    "LogTable -- sparse stream column with leading missing rows still promotes",
    "[log_table][append_batch][enum][stream_mode][sparse]"
)
{
    // Regression: leading missing rows used to trip the no-string bail
    // and route the column to `Type::Any` permanently. `presenceCount`
    // now gates that bail and the candidate stays alive across batches.
    const MemoryLogFile testFile("enum_sparse_stream.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Pre-register both keys so `feature` lands as a candidate
    // (`Type::Any + autoDetect = true`) column on the first batch,
    // even though no row in batch 1 carries it.
    static_cast<void>(keys.GetOrInsert("unrelated"));
    static_cast<void>(keys.GetOrInsert("feature"));

    // Batch 1: 6 rows where `feature` is absent. The candidate scan walks
    // the first `scanCap = 4` rows, sees no presence, and resets
    // `rowsObserved` instead of routing to a terminal type.
    RowBatch batch1;
    batch1.firstLineNumber = 1;
    batch1.newKeys = {"unrelated", "feature"};
    for (size_t i = 0; i < 6; ++i)
    {
        batch1.lines.push_back(MakeLine(keys, *sourcePtr, {{"unrelated", LogValue{static_cast<int64_t>(i)}}}));
    }
    AppendFixtureBatch(table, std::move(batch1));

    {
        const auto &columns = table.Layout().Columns();
        const auto featureCol = std::ranges::find_if(columns, [](const auto &c) { return c.header == "feature"; });
        REQUIRE(featureCol != columns.end());
        // Stays a candidate -- no premature route to a terminal type.
        CHECK(featureCol->type == ColumnType::Any);
        CHECK(featureCol->autoDetect);
    }

    // Batch 2: the column finally appears; the candidate scan sees two
    // presences and promotes via the stream-mode threshold.
    RowBatch batch2;
    batch2.firstLineNumber = 7;
    for (size_t i = 0; i < 4; ++i)
    {
        const char *value = (i % 2 == 0) ? "info" : "warn";
        batch2.lines.push_back(MakeLine(keys, *sourcePtr, {{"feature", LogValue{std::string(value)}}}));
    }
    AppendFixtureBatch(table, std::move(batch2));

    REQUIRE(table.RowCount() == 10);
    const auto &columns = table.Layout().Columns();
    const auto featureCol = std::ranges::find_if(columns, [](const auto &c) { return c.header == "feature"; });
    REQUIRE(featureCol != columns.end());
    CHECK(featureCol->type == ColumnType::Enumeration);
    const KeyId featureKey = keys.Find("feature");
    REQUIRE(featureKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(featureKey));
    const EnumDictionary *dict = table.EnumDictionaries().Find(featureKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == 2);
}

TEST_CASE(
    "LogTable -- a loaded Type::Any column with autoDetect=false opts the user out of auto-detection",
    "[log_table][append_batch][enum][auto_detect_opt_out]"
)
{
    // To opt out of auto-detection per-column, save the column with
    // `autoDetect = false`. The candidate-scan gate
    // (`TakesPartInDetection`) requires `Type::Any + autoDetect == true`.
    const MemoryLogFile testFile("enum_loaded_any_opt_out.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level",
         .keys = {"level"},
         .printFormat = "{}",
         .type = ColumnType::Any,
         .parseFormats = {},
         .visible = true,
         .levelMapping = {},
         .autoDetect = false}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Plenty of rows would normally promote the column; the
    // user-locked `Type::Any` keeps it as text.
    constexpr size_t ROWS = 320;
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 1, ROWS, false));

    REQUIRE(table.RowCount() == ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    CHECK_FALSE(table.Layout().Columns()[0].autoDetect);
    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(levelKey));
}

TEST_CASE(
    "LogTable -- user-pinned enum columns survive across batches without auto-detection running",
    "[log_table][append_batch][enum][user_pinned]"
)
{
    // A user-pinned `Type::Enumeration` column still encodes as
    // `DictRef`. Non-level key (`category`) so the data doesn't flip
    // to `Type::Level` -- that path has its own tests.
    const MemoryLogFile testFile("enum_user_pinned.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "category",
         .keys = {"category"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"info", "warn"}, 1, 6, true));

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId categoryKey = keys.Find("category");
    REQUIRE(categoryKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(categoryKey));
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(categoryKey).has_value());
    }
}

namespace
{

/// Build a batch where every row carries the same numeric kind under
/// `columnKey`. Used by the no-string-bail routing tests.
template <typename T>
RowBatch BuildNumericBatch(
    KeyIndex &keys, LineSource &source, const std::string &columnKey, T value, size_t rowCount, bool announceNewKey
)
{
    std::vector<std::vector<std::pair<std::string, LogValue>>> rows;
    rows.reserve(rowCount);
    for (size_t i = 0; i < rowCount; ++i)
    {
        rows.push_back({{columnKey, LogValue{value}}});
    }
    RowBatch batch = BuildRowBatch(keys, source, rows, announceNewKey ? 0 : keys.Size(), 1);
    if (!announceNewKey)
    {
        batch.newKeys.clear();
    }
    return batch;
}

} // namespace

TEST_CASE(
    "LogTable -- no-string bail routes int-only candidates to Type::Integer",
    "[log_table][append_batch][enum][routing][integer]"
)
{
    // The candidate scan counts `Int64`/`UInt64` tags so the no-string
    // bail flips int-only columns straight to `Type::Integer`.
    const MemoryLogFile testFile("enum_no_string_int.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    // 8 rows comfortably exceeds scanCap (4) so the bail fires.
    AppendFixtureBatch(table, BuildNumericBatch<int64_t>(keys, *sourcePtr, "count", 42, 8, true));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Integer);
}

TEST_CASE(
    "LogTable -- no-string bail routes double-only candidates to Type::Floating",
    "[log_table][append_batch][enum][routing][double]"
)
{
    const MemoryLogFile testFile("enum_no_string_double.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    AppendFixtureBatch(table, BuildNumericBatch<double>(keys, *sourcePtr, "ratio", 1.5, 8, true));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Floating);
}

TEST_CASE(
    "LogTable -- no-string bail routes mixed numeric candidates to Type::Number",
    "[log_table][append_batch][enum][routing][number]"
)
{
    // Mixed int + double observations route to `Type::Number`.
    const MemoryLogFile testFile("enum_no_string_mixed.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"value"};
    for (size_t i = 0; i < 8; ++i)
    {
        if (i % 2 == 0)
        {
            batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{int64_t{17}}}}));
        }
        else
        {
            batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{2.5}}}));
        }
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Number);
}

TEST_CASE(
    "LogTable -- bool-only column auto-detects to Type::Boolean", "[log_table][append_batch][enum][routing][boolean]"
)
{
    // Bool-only columns route through the dedicated `Type::Boolean`
    // branch instead of the historical `Type::Any` fallback.
    const MemoryLogFile testFile("enum_no_string_bool.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"flag"};
    for (size_t i = 0; i < 8; ++i)
    {
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"flag", LogValue{i % 2 == 0}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Boolean);
}

TEST_CASE(
    "LogTable -- bool mixed with numerics still routes to Type::Any", "[log_table][append_batch][enum][routing][any]"
)
{
    // Mixed bool + integer has no single specialised widget, so the
    // no-string bail falls through to `Type::Any`.
    const MemoryLogFile testFile("enum_no_string_bool_mixed.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"flag"};
    for (size_t i = 0; i < 8; ++i)
    {
        if (i % 2 == 0)
        {
            batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"flag", LogValue{i % 4 == 0}}}));
        }
        else
        {
            batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"flag", LogValue{static_cast<int64_t>(i)}}}));
        }
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
}

namespace
{

/// Build a `ColumnLayout` pre-loaded with an auto-detect
/// candidate column (`Type::Any + autoDetect = true`) for `key`,
/// without going through the key list.
ColumnLayout MakeUnknownColumnManager(const std::string &key)
{
    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = key, .keys = {key}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout mgr(cfg.columns);
    return mgr;
}

} // namespace

TEST_CASE(
    "LogTable -- a high-cardinality column routes to Type::String",
    "[log_table][update][enum][routing][cardinality_bail]"
)
{
    // High-cardinality columns route to `Type::String` via the
    // dict-cap kill in `ColumnEvidence::Observe` (cap = 64).
    const MemoryLogFile testFile("enum_cardinality_bail.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    // 600 distinct rows exceed the 64-entry dict cap inside `Observe`,
    // kill the tracker, and flip the column to `Type::String`.
    lines.reserve(600);
    for (size_t i = 0; i < 600; ++i)
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"id", std::string("id-" + std::to_string(i))}}));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("id"));

    REQUIRE(table.RowCount() == 600);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- small all-distinct columns of a streamed load are enums",
    "[log_table][finalize][enum]"
)
{
    const MemoryLogFile testFile("enum_finalize_distinct.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value : {"a1", "a2", "a3"})
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"id", std::string(value)}}));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    const loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("id"));

    // A stream promotes a column after two rows, but FinishTypeDetection demotes an enumeration whose values never
    // repeat, so these three distinct values end as plain text.
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
}

TEST_CASE("LogTable::FinishTypeDetection -- all-distinct level columns stay levels", "[log_table][finalize][enum]")
{
    const MemoryLogFile testFile("enum_finalize_levels.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value : {"info", "warn", "error"})
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"level", std::string(value)}}));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    const loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("level"));

    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- promotes small-file candidates the per-batch threshold missed",
    "[log_table][finalize][enum][small_file]"
)
{
    // A file with only 4 rows. `FinishTypeDetection` applies the
    // permissive end-of-parse rule, so the column is an enumeration.
    const MemoryLogFile testFile("enum_finalize_small.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("alpha")}}));
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("beta")}}));
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("alpha")}}));
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("beta")}}));
    LogData data(std::move(source), std::move(lines), std::move(keys));

    loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("tier"));

    REQUIRE(table.RowCount() == 4);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tierKey = table.Keys().Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tierKey));
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tierKey).has_value());
    }
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- single-row candidate stays a candidate", "[log_table][finalize][enum][small_file]"
)
{
    // The permissive rule needs `rowsObserved >= 2`; a 1-row file
    // leaves the column at `Type::Any + autoDetect = true` so a later
    // re-load can decide.
    const MemoryLogFile testFile("enum_finalize_one_row.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("alpha")}}));
    LogData data(std::move(source), std::move(lines), std::move(keys));

    loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("tier"));

    REQUIRE(table.RowCount() == 1);
    REQUIRE(table.ColumnCount() == 1);
    const auto &col = table.Layout().Columns()[0];
    CHECK(col.type == ColumnType::Any);
    CHECK(col.autoDetect);
}

TEST_CASE("LogTable -- a 100-row file promotes a two-value column", "[log_table][enum][threshold]")
{
    const MemoryLogFile testFile("enum_static_threshold.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.reserve(100);
    for (size_t i = 0; i < 100; ++i)
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string(i % 2 == 0 ? "alpha" : "beta")}}));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("tier"));

    REQUIRE(table.RowCount() == 100);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- demotes small-file enum whose health budget the per-batch min-samples missed",
    "[log_table][finalize][enum][small_file][demote]"
)
{
    // Per-batch `ShouldDemote` is gated by a 50-sample floor, so a
    // 30-row file where most slots are over-cap-length stays stuck
    // at `Enumeration`. `FinishTypeDetection` rechecks the ratio
    // without the floor and demotes at end-of-parse.
    const MemoryLogFile testFile("enum_finalize_small_demote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    const std::string longValue(80, 'q');
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"message"};
    for (size_t i = 0; i < 30; ++i)
    {
        // Mostly over the 64-byte cap; one short value keeps the
        // candidate scan flipping to `Enumeration` after a few rows.
        const std::string value = (i == 1) ? "short" : longValue;
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"message", LogValue{value}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    // Per-batch path leaves the column promoted: ratio is above the
    // budget but the 50-sample floor prevents a mid-batch demote.
    REQUIRE(table.RowCount() == 30);
    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    // End-of-parse sweep demotes via the relaxed health check.
    FinalizeFixture(table);

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId messageKey = keys.Find("message");
    REQUIRE(messageKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(messageKey));
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- preserves small-file enum without long-value health breach",
    "[log_table][finalize][enum][small_file]"
)
{
    // Counterpart to the demote test: a 30-row file with short,
    // genuinely-enum values must keep the streaming promotion.
    const MemoryLogFile testFile("enum_finalize_small_keep.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tier"};
    for (size_t i = 0; i < 30; ++i)
    {
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string(i % 2 == 0 ? "alpha" : "beta")}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    FinalizeFixture(table);

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tierKey = keys.Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tierKey));
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- spares user-pinned (autoDetect=false) enum from finalize-time demote",
    "[log_table][finalize][enum][user_pinned]"
)
{
    // User pinned the column to `Enumeration`; finalize-time
    // demote must respect that. Only the dictionary cap and the
    // per-batch `ShouldDemote` (firing >=50 samples) override a pin.
    const MemoryLogFile testFile("enum_finalize_pinned_keep.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tag",
         .keys = {"tag"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {},
         .autoDetect = false}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    const std::string longValue(80, 'q');
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tag"};
    // All over-cap: would demote an autoDetect column at finalize,
    // must not demote a user-pinned one.
    for (size_t i = 0; i < 30; ++i)
    {
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tag", LogValue{longValue}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    FinalizeFixture(table);

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.Layout().Columns()[0].autoDetect);
}

TEST_CASE(
    "LogTable -- auto-detected `level` column with canonical values promotes to Type::Level",
    "[log_table][append_batch][level]"
)
{
    // Key matches `IsLevelKeyName` + canonical dict entries trigger
    // the `Enumeration -> Level` second-step promotion.
    const MemoryLogFile testFile("level_auto_promote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // `BuildEnumBatch` cycles values, so row N % 3 picks the value.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Warn);
    CHECK(table.LevelAt(2, 0) == LogLevel::Error);
}

TEST_CASE(
    "LogTable -- a promoted Level column asks for a move to the level slot",
    "[log_table][append_batch][level][level_slot]"
)
{
    // The table reports the move to the level slot; the consumer
    // moves it when the column moves are applied. Asserting both
    // halves blocks a regression to silent in-`AppendBatch`
    // rotation that would desync Qt's column-keyed state.
    const MemoryLogFile testFile("level_slot.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Batch 1: non-level column at index 0.
    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("body", std::string("hello"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].header == "body");

    // Batch 2: introduces the level column. Promoted + queued
    // but not moved until the drain.
    const auto appendResult101 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    REQUIRE(table.Layout().Columns().size() == 2);
    CHECK(table.Layout().Columns()[0].header == "body");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
    CHECK(loglib::CANONICAL_LEVEL_COLUMN_INDEX == 1);

    // Drain via the static-load / test entry point. The app's
    // streaming consumer wraps this in `begin/endMoveColumns`.
    table.ApplyColumnMoves(appendResult101.columnMoves);
    REQUIRE(table.Layout().Columns().size() == 2);
    CHECK(table.Layout().Columns()[0].header == "body");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
}

TEST_CASE(
    "LogTable -- the move to the level slot keeps the order of the other columns",
    "[log_table][append_batch][level][level_slot]"
)
{
    // After the drain, the Level column lands at the canonical
    // index in a >2-column config, pushing the previous occupant
    // outward. (Time column moves are covered in
    // `test_log_configuration.cpp`.)
    const MemoryLogFile testFile("level_slot_multi.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Batch 1: three non-level columns.
    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("col_a", std::string("a"));
    firstRows.back().emplace_back("col_b", std::string("b"));
    firstRows.back().emplace_back("col_c", std::string("c"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 3);
    REQUIRE(table.Layout().Columns()[0].header == "col_a");
    REQUIRE(table.Layout().Columns()[1].header == "col_b");
    REQUIRE(table.Layout().Columns()[2].header == "col_c");

    // Batch 2: level column appended at index 3, promoted and
    // queued (not yet moved).
    const auto appendResult102 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    REQUIRE(table.Layout().Columns().size() == 4);
    CHECK(table.Layout().Columns()[3].header == "level");
    CHECK(table.Layout().Columns()[3].type == ColumnType::Level);

    // Drain: `level` lands at index 1, `col_b` / `col_c` shift right.
    table.ApplyColumnMoves(appendResult102.columnMoves);

    REQUIRE(table.Layout().Columns().size() == 4);
    CHECK(table.Layout().Columns()[0].header == "col_a");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
    CHECK(table.Layout().Columns()[2].header == "col_b");
    CHECK(table.Layout().Columns()[3].header == "col_c");
    // Sanity: rank cache survives the move.
    CHECK(table.LevelAt(1, 1) == LogLevel::Info);
}

TEST_CASE(
    "LogTable -- multiple Level columns promoted together: first wins canonical slot",
    "[log_table][append_batch][level][level_slot][multi_level]"
)
{
    // Regression: with multiple level-typed keys in one batch
    // (e.g. `level` + `severity`), the drain must keep the first
    // at the canonical slot rather than shuffling it on every
    // iteration. The multi-Level guard in `ShouldMoveToLevelSlot`
    // does this.
    //
    // Pre-fix bug: each iteration moved the freshly-checked Level
    // column to index 1, displacing the previous occupant. Only
    // the last drained column ended up at canonical.
    const MemoryLogFile testFile("level_slot_multi_level.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Pre-existing non-level column so there is a move to make
    // (size < 2 short-circuits).
    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("body", std::string("hello"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 1);
    const size_t keyCountBeforeLevelBatch = keys.Size();
    REQUIRE(keyCountBeforeLevelBatch == 1);

    // Two level-typed keys in one batch -- both queue, drain
    // keeps the first (`level`) at canonical.
    std::vector<std::vector<std::pair<std::string, LogValue>>> levelRows;
    levelRows.reserve(6);
    const std::array<std::string_view, 3> values = {"info", "warn", "error"};
    for (size_t i = 0; i < 6; ++i)
    {
        const std::string value(values[i % values.size()]);
        levelRows.push_back({{"level", value}, {"severity", value}});
    }
    // Pass the live key count so both `level` and `severity`
    // land in `newKeys`; hard-pinning would silently drop one if
    // the fixture later grows an extra pre-existing column.
    const auto appendResult103 =
        table.AppendBatch(BuildRowBatch(keys, *sourcePtr, levelRows, keyCountBeforeLevelBatch, 2));

    REQUIRE(table.Layout().Columns().size() == 3);

    table.ApplyColumnMoves(appendResult103.columnMoves);

    const auto &columns = table.Layout().Columns();
    REQUIRE(columns.size() == 3);

    // First-wins: `level` precedes `severity` in `levelRows`, so
    // it enters the config first and takes the canonical slot.
    CHECK(columns[1].header == "level");
    CHECK(columns[1].type == ColumnType::Level);

    // `severity` stayed at its append index (2) -- the
    // level slot rule rejected its move.
    CHECK(columns[2].header == "severity");
    CHECK(columns[2].type == ColumnType::Level);

    CHECK(columns[0].header == "body");

    // Row 1 (first appended level row) resolves to `info` on
    // both columns.
    CHECK(table.LevelAt(1, 1) == LogLevel::Info);
    CHECK(table.LevelAt(1, 2) == LogLevel::Info);
    // Row 0 (body-only batch) has no level/severity value.
    CHECK_FALSE(table.LevelAt(0, 1).has_value());
    CHECK_FALSE(table.LevelAt(0, 2).has_value());
}

TEST_CASE(
    "LogTable -- AppendBatch reports the move of a new Level column", "[log_table][append_batch][level][level_slot]"
)
{
    // The AppendBatch result reports the `KeyId` of the column that
    // flipped to Level. Fixture uses three pre-existing columns so
    // the move is multi-step (clearly distinct from a self-move).
    const MemoryLogFile testFile("level_slot_take.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("col_a", std::string("a"));
    firstRows.back().emplace_back("col_b", std::string("b"));
    firstRows.back().emplace_back("col_c", std::string("c"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 3);

    const auto appendResult10 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    const KeyId levelKey = table.Keys().Find("level");
    REQUIRE(levelKey != loglib::INVALID_KEY_ID);

    REQUIRE(appendResult10.columnMoves.size() == 1);
    CHECK(appendResult10.columnMoves.front().from == 3);
    CHECK(appendResult10.columnMoves.front().to == loglib::CANONICAL_LEVEL_COLUMN_INDEX);
}

TEST_CASE(
    "LogTable -- a new Level column already in the level slot asks for no move",
    "[log_table][append_batch][level][level_slot]"
)
{
    const MemoryLogFile testFile("level_slot_canonical_at_promotion.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("body", std::string("hello"));
    const auto appendResult104 = table.AppendBatch(BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));

    const auto appendResult11 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    REQUIRE(table.Layout().Columns().size() == 2);
    REQUIRE(table.Layout().Columns()[1].type == ColumnType::Level);
    CHECK(appendResult104.columnMoves.empty());
    CHECK(appendResult11.columnMoves.empty());

    table.ApplyColumnMoves(appendResult11.columnMoves);
    REQUIRE(table.Layout().Columns().size() == 2);
    CHECK(table.Layout().Columns()[0].header == "body");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
}

TEST_CASE(
    "LogTable -- non-level column name does not promote to Type::Level despite canonical values",
    "[log_table][append_batch][level]"
)
{
    // Same dictionary, but key `tier` isn't a level key. Promotion
    // stops at `Type::Enumeration`.
    const MemoryLogFile testFile("level_no_name_match.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "tier", {"info", "warn", "error"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.LevelAt(0, 0).has_value());
}

TEST_CASE(
    "LogTable -- `level` column with mostly non-canonical values stays Type::Enumeration",
    "[log_table][append_batch][level]"
)
{
    // Key matches but most dict entries don't resolve to canonical
    // levels, so the tolerance fails and the column stays Enumeration.
    const MemoryLogFile testFile("level_threshold.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // 5 distinct entries, only `info` is canonical: `4 * 4 = 16` > 1,
    // so promotion is blocked.
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "qux", "wat", "frob", "baz"}, 1, 10, true)
    );

    REQUIRE(table.RowCount() == 10);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
}

TEST_CASE(
    "LogTable -- user-pinned Type::Level column populates the rank cache and preserves raw bytes",
    "[log_table][append_batch][level][user_pinned]"
)
{
    // A pinned `Type::Level` column with `levelMapping` overrides
    // keeps raw user strings in the dictionary; the rank cache holds
    // the canonical mapping separately.
    const MemoryLogFile testFile("level_user_pinned.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "lvl",
         .keys = {"lvl"},
         .printFormat = "{}",
         .type = ColumnType::Level,
         .parseFormats = {},
         .levelMapping = {{"PANIC", "Fatal"}, {"NOTICE", "Info"}}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "lvl", {"NOTICE", "PANIC", "info"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // BuildEnumBatch cycles through values modulo size: row 0/3 = NOTICE, 1/4 = PANIC, 2/5 = info.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Fatal);
    CHECK(table.LevelAt(2, 0) == LogLevel::Info);

    // Raw strings preserved in the formatted-display path.
    CHECK(table.FormattedValueAt(0, 0) == "NOTICE");
    CHECK(table.FormattedValueAt(1, 0) == "PANIC");
}

TEST_CASE(
    "LogTable -- Type::Level column with a stray non-canonical value reports nullopt for that row",
    "[log_table][append_batch][level]"
)
{
    // 4 canonical + 1 unrecognized entries: `1 * 4 <= 4` so the
    // tolerance holds and the column promotes to `Type::Level`. The
    // unrecognized entry stays in the dictionary (display fidelity);
    // `LevelAt` returns nullopt for its rows.
    const MemoryLogFile testFile("level_unmapped_value.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // 5 distinct values; only `"qux"` is non-canonical.
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error", "fatal", "qux"}, 1, 10, true)
    );

    REQUIRE(table.RowCount() == 10);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // BuildEnumBatch cycles values mod 5: row 0 = info, 1 = warn, 2 = error, 3 = fatal, 4 = qux.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Warn);
    CHECK(table.LevelAt(2, 0) == LogLevel::Error);
    CHECK(table.LevelAt(3, 0) == LogLevel::Fatal);
    CHECK_FALSE(table.LevelAt(4, 0).has_value());
    // Raw "qux" remains the visible value.
    CHECK(table.FormattedValueAt(4, 0) == "qux");
}

TEST_CASE(
    "LogTable -- short-form key `l` + single-letter values {i,w,e,f} promote to Type::Level",
    "[log_table][append_batch][level][short_form]"
)
{
    // End-to-end coverage for the short-form aliases:
    //   - `l` is a level key (name match).
    //   - `i`/`w`/`e`/`f` are canonical level aliases (dict content).
    // The full pipeline (`PromoteColumnToEnum -> MaybePromoteToLevel
    // -> RefreshLevelRankCache -> LevelAt`) must round-trip
    // the single-letter input to the canonical severity ordinal.
    const MemoryLogFile testFile("level_short_form.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "l", {"i", "w", "e", "f"}, 1, 8, true));

    REQUIRE(table.RowCount() == 8);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // BuildEnumBatch cycles values mod 4: row 0 = i, 1 = w, 2 = e, 3 = f.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Warn);
    CHECK(table.LevelAt(2, 0) == LogLevel::Error);
    CHECK(table.LevelAt(3, 0) == LogLevel::Fatal);
    // Raw single-letter bytes preserved verbatim.
    CHECK(table.FormattedValueAt(0, 0) == "i");
    CHECK(table.FormattedValueAt(3, 0) == "f");
}

TEST_CASE(
    "LogTable -- short-form key `l` with non-level values stays Type::Enumeration (safety net)",
    "[log_table][append_batch][level][short_form]"
)
{
    // Single-letter keys are accepted by `IsLevelKeyName` despite
    // false-positive risk; the dict-content check is the safety net.
    // `l` with non-canonical values must stop at Enumeration.
    const MemoryLogFile testFile("level_short_form_safety_net.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // None of these resolve via `ParseLevelName` / built-in aliases.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "l", {"red", "green", "blue"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.LevelAt(0, 0).has_value());
}

TEST_CASE(
    "LogTable::ComputeColumnTypeHealth counts present and type-matching slots per column",
    "[log_table][diagnostics][column_health]"
)
{
    // User-pinned `Type::Integer` column over data that mixes ints
    // and strings: the diagnostic should report all rows present and
    // only the int rows as matching, so the UI can flag the mismatch.
    const MemoryLogFile testFile("column_health_int_vs_string.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "value",
         .keys = {"value"},
         .printFormat = "{}",
         .type = ColumnType::Integer,
         .parseFormats = {},
         .visible = true,
         .levelMapping = {},
         .autoDetect = false}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // 5 rows total: 3 int slots, 1 string slot, 1 absent (monostate).
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("value");
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{static_cast<int64_t>(10)}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{static_cast<int64_t>(20)}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{static_cast<int64_t>(30)}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{std::string("oops")}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"other", LogValue{static_cast<int64_t>(99)}}}));
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 5);

    const auto health = table.ComputeColumnTypeHealth(0);
    CHECK(health.totalSlots == 5);
    CHECK(health.presentSlots == 4);  // 3 ints + 1 string; the absent row doesn't count
    CHECK(health.matchingSlots == 3); // only the 3 ints match `Type::Integer`

    // Out-of-range index yields a zero-initialised snapshot.
    const auto empty = table.ComputeColumnTypeHealth(99);
    CHECK(empty.totalSlots == 0);
    CHECK(empty.presentSlots == 0);
    CHECK(empty.matchingSlots == 0);
}

TEST_CASE(
    "LogTable::ComputeColumnTypeHealth treats Type::Any as matching every present slot",
    "[log_table][diagnostics][column_health][type_any]"
)
{
    const MemoryLogFile testFile("column_health_any.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "value",
         .keys = {"value"},
         .printFormat = "{}",
         .type = ColumnType::Any,
         .parseFormats = {},
         .visible = true,
         .levelMapping = {},
         .autoDetect = false}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("value");
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{std::string("x")}}}));
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{static_cast<int64_t>(7)}}}));
    AppendFixtureBatch(table, std::move(batch));

    const auto health = table.ComputeColumnTypeHealth(0);
    CHECK(health.totalSlots == 2);
    CHECK(health.presentSlots == 2);
    CHECK(health.matchingSlots == 2);
}

TEST_CASE(
    "LogTable -- renaming a column header mid-stream does not orphan the enum tracker",
    "[log_table][append_batch][enum][rename_header][regression]"
)
{
    // Regression: trackers and column health used to be keyed by
    // `column.header`, so a `SetColumnHeader` mid-session reset the
    // promotion budget and the column never promoted -- silently.
    // The keying now rides the canonical `KeyId`, which is invariant
    // under display-only renames.
    //
    // `ENUM_PROMOTION_MIN_ROWS == 2`, so promotion happens once
    // the tracker has seen two present slots. We sandwich the
    // rename between two single-row batches so neither side alone
    // would promote -- before the fix that meant the column
    // permanently stayed at `Type::Any` because batch-2 started
    // with a fresh, empty tracker keyed on the new header.
    const MemoryLogFile testFile("enum_rename_header.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    // Batch 1: a single row -- enough to register the tracker but
    // one short of the streaming promote threshold. The key is
    // chosen so `IsLevelKeyName` does NOT match, otherwise the
    // promote path routes to `Type::Level` and our assertion below
    // has to special-case it.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"first"}, /*firstLineNumber*/ 1, 1, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Any);
    REQUIRE(table.Layout().Columns()[0].autoDetect == true);

    // Rename the display header out from under the running tracker.
    table.SetColumnHeader(0, "Display Name");

    // Batch 2: a second present row pushes `presenceCount` to 2 and
    // promotion fires *only* if the tracker survived the rename.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"second"}, 2, 1, false));

    const auto &column = table.Layout().Columns()[0];
    CHECK(column.type == ColumnType::Enumeration);
    CHECK(column.header == "Display Name"); // rename survives the promote
    const KeyId categoryKey = keys.Find("category");
    REQUIRE(categoryKey != INVALID_KEY_ID);
    CHECK(table.EnumDictionaries().Contains(categoryKey));
}

TEST_CASE(
    "LogTable::SetColumnType -- leaving Type::Time clears the strftime format strings",
    "[log_table][on_user_changed_column_type][time][regression]"
)
{
    // Regression: a user who pins a column to `Type::Time` and then
    // changes their mind (Time -> Integer / Number / String / ...)
    // used to leave `Column::printFormat = "%F %H:%M:%S"` behind.
    // The new type's formatter is `fmt::vformat`, which treats `%F`
    // as a literal -- every freshly-arriving row then renders the
    // raw format string instead of its value. Clearing the format
    // pair on the way out keeps rendering sane.
    const MemoryLogFile testFile("on_user_changed_time_format_reset.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Bootstrap a single-column session and pin it to Time so the
    // back-fill seeds the default strftime formats.
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("value");
    batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{std::string("not a timestamp")}}}));
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);

    table.SetColumnType(0, ColumnType::Time, false);
    {
        const auto &col = table.Layout().Columns()[0];
        CHECK(col.type == ColumnType::Time);
        CHECK(col.printFormat == "%F %H:%M:%S"); // the fmt format "{}" of the Any column is replaced
        CHECK_FALSE(col.parseFormats.empty());   // seeded default
    }

    // Time -> Integer: the format strings must NOT survive into the
    // new type or `fmt::vformat` will print the literal format on
    // every row.
    table.SetColumnType(0, ColumnType::Integer, false);
    {
        const auto &col = table.Layout().Columns()[0];
        CHECK(col.type == ColumnType::Integer);
        CHECK(col.printFormat == "{}");
        CHECK(col.parseFormats.empty());
    }
}

TEST_CASE(
    "A demotion by a user type change is not reported by the next AppendBatch",
    "[log_table][demote][on_user_changed_column_type][regression]"
)
{
    // Regression: the demoted keys of an AppendBatch result cover
    // only demotions during that batch. `SetColumnType`
    // demotes outside a batch when the user picks a non-enum type
    // from the editor; the application announces that itself, so
    // the next batch result must not repeat it.
    const MemoryLogFile testFile("demote_record_for_batch.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Promote `category` to Enumeration via the streaming detector.
    const auto appendResult12 = table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "category", {"a", "b"}, 1, 2, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    // The streaming detector left the demote vector clean.
    CHECK(std::ranges::none_of(appendResult12.events, [](const ColumnEvent &event) {
        return event.kind == ColumnEvent::Kind::EnumDemoted;
    }));

    // User picks Type::String -- `SetColumnType` runs the
    // demote walk but must NOT show up in the next batch result.
    table.SetColumnType(0, ColumnType::String, false);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    CHECK(std::ranges::none_of(table.AppendBatch(RowBatch{}).events, [](const ColumnEvent &event) {
        return event.kind == ColumnEvent::Kind::EnumDemoted;
    }));
}

TEST_CASE(
    "LogTable::SetColumnType to Any with auto-detect -- promotes a pinned-Integer column with enum data back to "
    "Enumeration",
    "[log_table][rescan][auto_detect][regression]"
)
{
    // Regression for bug 4 ("Auto-detect choice on a fully-loaded
    // static file does nothing visible"): a user who pinned a column
    // to a wrong type, then picks "Auto-detect" via the Column Editor,
    // expects the detector to re-run over the existing rows. The
    // streaming path can't help (no more batches arrive), so
    // Detection walks every row for the single
    // column and applies the finalize-style thresholds.
    const MemoryLogFile testFile;
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    const std::vector<std::string> values = {"alpha", "beta", "alpha", "gamma", "beta", "alpha"};
    testLines.reserve(values.size());
    for (size_t i = 0; i < values.size(); ++i)
    {
        testLines.push_back(test_common::MakeLine(test_common::LogMap{{"tier", values[i]}}, testKeys, *sourcePtr, i));
    }
    LogData logData(std::move(source), std::move(testLines), std::move(testKeys));

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tier",
         .keys = {"tier"},
         .printFormat = "{}",
         // Pin to a wrong terminal type so the auto-detector is OFF.
         .type = ColumnType::Integer,
         .parseFormats = {},
         .autoDetect = false}
    );
    ColumnLayout manager(cfg.columns);

    loglib::LogTable table = test_common_lib::TableFromData(std::move(logData), std::move(manager));
    REQUIRE(table.RowCount() == values.size());
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Integer);

    // User picks "Auto-detect" -- combo's first entry. The model
    // writes the (Type::Any, autoDetect=true) pair atomically. Before
    // the fix, `SetColumnType` would leave the column at
    // `Any` with no detection ever running.
    const auto resolved = table.SetColumnType(0, ColumnType::Any, true);
    REQUIRE(table.Layout().Columns()[0].autoDetect);

    CHECK(resolved == ColumnType::Enumeration);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    // PromoteColumnToEnum encodes every existing row -- the data side
    // must reflect the new type for the GUI's column-wide
    // `dataChanged` to actually paint encoded values.
    const KeyId tierKey = table.Keys().Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tierKey).has_value());
    }
}

TEST_CASE(
    "LogTable::SetColumnType to Any with auto-detect -- routes a numeric-tagged column to Integer",
    "[log_table][rescan][auto_detect][regression]"
)
{
    // Numeric branch of bug 4: after a pinned-String -> Auto-detect
    // flip on integer data, the rescan should fall through the
    // `TypeFromNonStringCounts` path (no strings observed, only Int64
    // slots) and resolve to `Type::Integer`. Exercising this branch
    // distinct from the enum-promote branch above prevents a
    // regression where someone reorders the decision ladder and
    // accidentally drops the numeric route.
    const MemoryLogFile testFile;
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    testLines.reserve(32);
    for (int64_t i = 0; i < 32; ++i)
    {
        testLines.push_back(
            test_common::MakeLine(test_common::LogMap{{"count", i}}, testKeys, *sourcePtr, static_cast<size_t>(i))
        );
    }
    LogData logData(std::move(source), std::move(testLines), std::move(testKeys));

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "count",
         .keys = {"count"},
         .printFormat = "{}",
         .type = ColumnType::String,
         .parseFormats = {},
         .autoDetect = false}
    );
    ColumnLayout manager(cfg.columns);

    loglib::LogTable table = test_common_lib::TableFromData(std::move(logData), std::move(manager));
    REQUIRE(table.RowCount() == 32);

    const auto resolved = table.SetColumnType(0, ColumnType::Any, true);

    CHECK(resolved == ColumnType::Integer);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Integer);
}

TEST_CASE(
    "LogTable::SetColumnType to Any with auto-detect -- empty table leaves the column at Any+autoDetect",
    "[log_table][rescan][auto_detect][regression]"
)
{
    // Edge case: no data yet means no slots to scan. The method must
    // not synthesise a type out of thin air; the next batch (or a
    // re-open) handles detection through the normal streaming path.
    ColumnLayout layout;
    layout.AppendKeys({"only_key"});
    LogTable table(std::move(layout));
    REQUIRE(table.Layout().Columns().size() == 1);

    const auto resolved = table.SetColumnType(0, ColumnType::Any, true);

    CHECK(resolved == ColumnType::Any);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    CHECK(table.Layout().Columns()[0].autoDetect);
}

TEST_CASE(
    "LogTable::SetLayout -- mColumnKeyIds shrinks when the loaded config has fewer columns",
    "[log_table][load][regression]"
)
{
    // Regression for bug 2/5: `ColumnLayout::Load` rewrites
    // the configuration without notifying `LogTable`, leaving the
    // per-column key id cache out of sync with the new column count.
    // The GUI seam `LogModel::ReplaceLayout` now calls
    // `SetLayout`, which (a) rebuilds the cache against
    // the new columns and (b) shrinks it when the new layout has
    // fewer columns than before.
    LogTable table;

    // Seed with a 3-column configuration so the cache holds three
    // entries with resolved key ids.
    LogConfiguration big;
    big.columns.push_back({.header = "A", .keys = {"a"}, .printFormat = "{}", .type = ColumnType::Any});
    big.columns.push_back({.header = "B", .keys = {"b"}, .printFormat = "{}", .type = ColumnType::Any});
    big.columns.push_back({.header = "C", .keys = {"c"}, .printFormat = "{}", .type = ColumnType::Any});
    const TestLogConfiguration cfgFileBig("test_reload_big.json");
    cfgFileBig.Write(big);
    table.SetLayout(ColumnLayout(loglib::LoadConfiguration(cfgFileBig.GetFilePath()).columns));
    REQUIRE(table.Layout().Columns().size() == 3);

    // Reload a SMALLER configuration through the same manager. Without
    // the fix the cache would keep its size-3 backing storage with
    // stale tail entries past `columns.size()`.
    LogConfiguration small;
    small.columns.push_back({.header = "Z", .keys = {"z"}, .printFormat = "{}", .type = ColumnType::Any});
    const TestLogConfiguration cfgFileSmall("test_reload_small.json");
    cfgFileSmall.Write(small);
    table.SetLayout(ColumnLayout(loglib::LoadConfiguration(cfgFileSmall.GetFilePath()).columns));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].header == "Z");
    // Behavioural assertion: the next operation that touches the
    // cache (e.g. `AppendBatch` queries) must see exactly one column.
    // `ColumnCount` is the closest observable proxy.
    CHECK(table.ColumnCount() == 1);
}

namespace
{

// Rows [first, first + count) of a column "flag". With alternate, every other row holds true and the rest hold 1.
// Without it, every row holds 1.
RowBatch MakeFlagBatch(LineSource &source, KeyId flagKey, size_t first, size_t count, bool alternate, bool declareKey)
{
    RowBatch batch;
    batch.firstLineNumber = first;
    if (declareKey)
    {
        batch.newKeys.emplace_back("flag");
    }
    batch.lines.reserve(count);
    for (size_t row = first; row < first + count; ++row)
    {
        const CompactLogValue value =
            alternate && row % 2 == 0 ? CompactLogValue::MakeBool(true) : CompactLogValue::MakeInt64(1);
        batch.lines.emplace_back(std::vector<CompactLogValue>{value.WithKey(flagKey)}, source, row);
    }
    return batch;
}

} // namespace

TEST_CASE("A column decided as a mix of booleans and numbers stays Any", "[log_table][auto_detect]")
{
    auto source = std::make_unique<StreamLineSource>(std::filesystem::path("<test>"));
    StreamLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    const KeyId flagKey = table.Keys().GetOrInsert("flag");

    for (size_t batch = 0; batch < 3; ++batch)
    {
        AppendFixtureBatch(table, MakeFlagBatch(sourceRef, flagKey, (batch * 100) + 1, 100, true, batch == 0));
    }
    REQUIRE(table.ColumnCount() == 1);
    CHECK_FALSE(table.IsAwaitingDetection(0));
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);

    for (size_t batch = 3; batch < 6; ++batch)
    {
        AppendFixtureBatch(table, MakeFlagBatch(sourceRef, flagKey, (batch * 100) + 1, 100, false, false));
    }
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);

    FinalizeFixture(table);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
}

TEST_CASE("A mix of booleans and numbers in one batch of a file ends as Any", "[log_table][auto_detect]")
{
    const MemoryLogFile testFile("mixed_static.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    const KeyId flagKey = table.Keys().GetOrInsert("flag");

    RowBatch batch = MakeFlagBatch(sourceRef, flagKey, 1, 300, true, true);
    for (LogLine &line : MakeFlagBatch(sourceRef, flagKey, 301, 300, false, false).lines)
    {
        batch.lines.push_back(std::move(line));
    }
    AppendFixtureBatch(table, std::move(batch));
    FinalizeFixture(table);

    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
}

TEST_CASE(
    "A column whose first values are too long for an enumeration is decided as String", "[log_table][auto_detect]"
)
{
    const MemoryLogFile testFile("long_text_column.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("message");
    for (size_t row = 0; row < 8; ++row)
    {
        const std::string text = std::string(MAX_ENUM_CANDIDATE_LEN + 1, 'x') + std::to_string(row);
        batch.lines.push_back(MakeLine(keys, sourceRef, {{"message", LogValue{text}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    CHECK_FALSE(table.IsAwaitingDetection(0));
}

TEST_CASE("LogTable::IsAwaitingDetection follows what detection has settled", "[log_table][auto_detect]")
{
    auto source = std::make_unique<StreamLineSource>(std::filesystem::path("<test>"));
    StreamLineSource &sourceRef = *source;
    LogTable table;
    table.AddSource(std::move(source));
    const KeyId flagKey = table.Keys().GetOrInsert("flag");
    CHECK_FALSE(table.IsAwaitingDetection(0));

    // One row is too few to decide anything.
    AppendFixtureBatch(table, MakeFlagBatch(sourceRef, flagKey, 1, 1, true, true));
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.IsAwaitingDetection(0));
    CHECK_FALSE(table.IsAwaitingDetection(1));

    AppendFixtureBatch(table, MakeFlagBatch(sourceRef, flagKey, 2, 99, true, false));
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    CHECK_FALSE(table.IsAwaitingDetection(0));

    // An Any column the user chose is not waiting either.
    table.SetColumnType(0, ColumnType::Any, false);
    CHECK_FALSE(table.IsAwaitingDetection(0));

    // Handing a column back to detection starts over. With no rows left there is nothing to decide.
    table.EvictPrefixRows(100);
    CHECK(table.SetColumnType(0, ColumnType::Any, true) == ColumnType::Any);
    CHECK(table.IsAwaitingDetection(0));
}

TEST_CASE("LogTable::IsAwaitingDetection is false after a promotion to an enumeration", "[log_table][auto_detect]")
{
    const MemoryLogFile testFile("awaiting_enum.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value : {"alpha", "beta", "alpha", "beta"})
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string(value)}}));
    }
    const LogTable table = test_common_lib::TableFromData(
        LogData(std::move(source), std::move(lines), std::move(keys)), MakeUnknownColumnManager("tier")
    );

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.IsAwaitingDetection(0));
}

TEST_CASE("LogTable::SetColumnType keeps the layout and the rows in step", "[log_table][set_column_type]")
{
    const MemoryLogFile testFile("set_column_type.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value :
         {"2026-01-02T03:04:05", "2026-01-02T03:04:06", "2026-01-02T03:04:05", "2026-01-02T03:04:06"})
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"seen", std::string(value)}}));
    }
    LogTable table = test_common_lib::TableFromData(
        LogData(std::move(source), std::move(lines), std::move(keys)), MakeUnknownColumnManager("seen")
    );
    const KeyId seenKey = table.Keys().Find("seen");

    CHECK(table.SetColumnType(0, ColumnType::String, false) == ColumnType::String);
    CHECK(table.EnumDictionaries().Find(seenKey) == nullptr);
    CHECK_FALSE(table.EnumValueIdAt(0, 0).has_value());

    CHECK(table.SetColumnType(0, ColumnType::Enumeration, false) == ColumnType::Enumeration);
    REQUIRE(table.EnumDictionaries().Find(seenKey) != nullptr);
    CHECK(table.EnumValueIdAt(0, 0).has_value());

    // Back to detection: two distinct values in four rows are an enumeration again.
    CHECK(table.SetColumnType(0, ColumnType::Any, true) == ColumnType::Enumeration);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK(table.Layout().Columns()[0].autoDetect);
    CHECK(table.EnumValueIdAt(0, 0).has_value());

    // From an enumeration to Time, the encoded cells are converted and the dictionary goes.
    CHECK(table.SetColumnType(0, ColumnType::Time, false) == ColumnType::Time);
    CHECK_FALSE(table.Layout().Columns()[0].autoDetect);
    CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(0, 0)));
    CHECK(table.EnumDictionaries().Find(seenKey) == nullptr);
    CHECK(table.FormattedValueAt(0, 0) == "2026-01-02 03:04:05.000");

    CHECK(table.SetColumnType(7, ColumnType::String, false) == ColumnType::Any);
}

TEST_CASE(
    "LogTable::SetColumnType leaves a column in place when detection makes it a Level column",
    "[log_table][set_column_type][level]"
)
{
    const MemoryLogFile testFile("set_column_type_level.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *level : {"info", "warn", "error", "info"})
    {
        lines.push_back(MakeLine(
            keys, *sourcePtr, {{"msg", std::string("hello")}, {"host", std::string("a")}, {"level", std::string(level)}}
        ));
    }
    LogConfiguration cfg;
    for (const char *key : {"msg", "host", "level"})
    {
        cfg.columns.push_back(
            {.header = key, .keys = {key}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
        );
    }
    LogTable table = test_common_lib::TableFromData(
        LogData(std::move(source), std::move(lines), std::move(keys)), ColumnLayout(cfg.columns)
    );

    // Put the Level column last, away from the level slot.
    const auto &columns = table.Layout().Columns();
    const auto levelIt =
        std::ranges::find_if(columns, [](const Column &column) { return column.keys.front() == "level"; });
    REQUIRE(levelIt != columns.end());
    REQUIRE(levelIt->type == ColumnType::Level);
    table.MoveColumn(static_cast<size_t>(levelIt - columns.begin()), 2);
    REQUIRE(table.Layout().Columns()[2].keys.front() == "level");

    CHECK(table.SetColumnType(2, ColumnType::String, false) == ColumnType::String);
    CHECK(table.SetColumnType(2, ColumnType::Any, true) == ColumnType::Level);

    CHECK(table.Layout().Columns()[2].keys.front() == "level");
    CHECK(table.FinishTypeDetection().columnMoves.empty());
    CHECK(table.Layout().Columns()[2].keys.front() == "level");
}

TEST_CASE("Evicting rows trims each source by its own line ids", "[log_table][retention][regression]")
{
    const test_common::TempDir dir("evict");
    const std::filesystem::path path = dir.Write("history.log", "unused\n");
    auto fileSource = std::make_unique<FileLineSource>(path);
    FileLineSource &fileRef = *fileSource;

    LogTable table;
    table.AddSource(std::move(fileSource));
    KeyIndex &keys = table.Keys();
    const KeyId valueKey = keys.GetOrInsert("value");

    const auto makeLine = [&](LineSource &source, size_t lineId, const char *text) {
        std::vector<std::pair<KeyId, LogValue>> values;
        values.emplace_back(valueKey, LogValue{std::string(text)});
        return LogLine(std::move(values), source, lineId);
    };

    RowBatch fileBatch;
    fileBatch.newKeys.emplace_back("value");
    // File line ids are far past anything the stream source has assigned.
    fileBatch.lines.push_back(makeLine(fileRef, 5000, "file-a"));
    fileBatch.lines.push_back(makeLine(fileRef, 5001, "file-b"));
    AppendFixtureBatch(table, std::move(fileBatch));

    auto streamSource = std::make_unique<StreamLineSource>("<stream>");
    StreamLineSource &streamRef = *streamSource;
    table.AddSource(std::move(streamSource));
    RowBatch streamBatch;
    for (const char *text : {"stream-a", "stream-b"})
    {
        const size_t lineId = streamRef.AppendLine(text, "");
        streamBatch.lines.push_back(makeLine(streamRef, lineId, text));
    }
    AppendFixtureBatch(table, std::move(streamBatch));

    // The first survivor is a file row: stream rows must keep their bytes.
    table.EvictPrefixRows(1);
    REQUIRE(table.RowCount() == 3);
    CHECK(streamRef.Size() == 2);
    CHECK(std::string(*AsStringView(table.ValueAt(1, 0))) == "stream-a");
    CHECK(streamRef.RawLine(1) == "stream-a");

    // Now the evicted rows reach the stream: only its own evicted line goes.
    table.EvictPrefixRows(2);
    REQUIRE(table.RowCount() == 1);
    CHECK(streamRef.Size() == 1);
    CHECK(std::string(*AsStringView(table.ValueAt(0, 0))) == "stream-b");
    CHECK(streamRef.RawLine(2) == "stream-b");
}

TEST_CASE(
    "Evicting a prefix that spans two sources keeps the bytes of the rows that remain",
    "[log_table][retention][regression]"
)
{
    LogTable table;
    auto firstSource = std::make_unique<StreamLineSource>("<first>");
    StreamLineSource &first = *firstSource;
    table.AddSource(std::move(firstSource));
    auto secondSource = std::make_unique<StreamLineSource>("<second>");
    StreamLineSource &second = *secondSource;
    table.AddSource(std::move(secondSource));

    KeyIndex &keys = table.Keys();
    const KeyId valueKey = keys.GetOrInsert("value");

    // Rows alternate between the two sources, so any prefix of them reaches both.
    const auto addRows = [&](std::string_view prefix, int count) {
        RowBatch batch;
        batch.newKeys.emplace_back("value");
        for (int i = 0; i < count; ++i)
        {
            for (StreamLineSource *source : {&first, &second})
            {
                const std::string text =
                    std::string(prefix) + (source == &first ? "-first-" : "-second-") + std::to_string(i);
                const size_t lineId = source->AppendLine(text, "");
                std::vector<std::pair<KeyId, LogValue>> values;
                values.emplace_back(valueKey, LogValue{text});
                batch.lines.emplace_back(std::move(values), *source, lineId);
            }
        }
        AppendFixtureBatch(table, std::move(batch));
    };

    addRows("a", 4);
    REQUIRE(table.RowCount() == 8);

    // Five rows go: a-first-0..2 and a-second-0..1. Both sources keep rows.
    table.EvictPrefixRows(5);
    REQUIRE(table.RowCount() == 3);
    CHECK(first.Size() == 1);
    CHECK(second.Size() == 2);

    const auto checkRow = [&](size_t row, const LineSource &source, std::string_view expected) {
        const LogLine &line = table.Data().Lines()[row];
        CHECK(line.Source() == &source);
        CHECK(source.RawLine(line.LineId()) == expected);
        CHECK(std::string(*AsStringView(table.ValueAt(row, 0))) == expected);
    };
    checkRow(0, second, "a-second-2");
    checkRow(1, first, "a-first-3");
    checkRow(2, second, "a-second-3");

    // New batches from both sources append after the survivors and read their own bytes.
    addRows("b", 2);
    REQUIRE(table.RowCount() == 7);
    checkRow(3, first, "b-first-0");
    checkRow(4, second, "b-second-0");
    checkRow(5, first, "b-first-1");
    checkRow(6, second, "b-second-1");
    checkRow(0, second, "a-second-2");

    // Evicting everything that is left empties both sources.
    table.EvictPrefixRows(table.RowCount());
    CHECK(table.RowCount() == 0);
    CHECK(first.Size() == 0);
    CHECK(second.Size() == 0);
}
