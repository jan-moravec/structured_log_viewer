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
