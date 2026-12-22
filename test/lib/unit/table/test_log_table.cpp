#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>
#include <loglib_test/time_zones.hpp>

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
using namespace loglib_test;

TEST_CASE("Initialize a LogTable with given LogData and ColumnLayout", "[log_table]")
{
    // Setup test data
    const std::string testFileText = "line1\nline2";
    auto source = IndexedMemorySource(testFileText, "test_file.json");
    FileLineSource *sourcePtr = source.get();

    // Create test log lines
    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    testLines.push_back(MakeLine(Fields{{"key1", std::string("value1")}}, testKeys, *sourcePtr, 0));
    testLines.push_back(MakeLine(Fields{{"key2", std::string("value2")}}, testKeys, *sourcePtr, 1));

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
    const LogTable logTable = TableFromData(std::move(logData), std::move(manager));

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
    CHECK(line0.Source()->Path() == "test_file.json");
    CHECK(line1.LineId() == 1);
    CHECK(line1.Source()->RawLine(line1.LineId()) == "line2");
    CHECK(line1.Source()->Path() == "test_file.json");
}

TEST_CASE("Appending a second LogData adds its source and its new keys", "[log_table]")
{
    // Setup initial test data
    const std::string testFileText = "file1\nfile2";
    auto source = IndexedMemorySource(testFileText, "log_file.json");
    FileLineSource *sourcePtr = source.get();

    // Create initial log lines
    KeyIndex initialKeys;
    std::vector<LogLine> initialLines;
    initialLines.push_back(MakeLine(Fields{{"key1", std::string("value1")}}, initialKeys, *sourcePtr, 0));

    LogData initialData(std::move(source), std::move(initialLines), std::move(initialKeys));

    // Create initial configuration
    LogConfiguration logConfiguration;
    logConfiguration.columns.push_back(
        {.header = "Header1", .keys = {"key1"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout manager(logConfiguration.columns);

    // Initialize LogTable with the initial data and configuration
    LogTable logTable = TableFromData(std::move(initialData), std::move(manager));

    // Verify initial state
    REQUIRE(logTable.RowCount() == 1);
    REQUIRE(logTable.ColumnCount() == 1);
    CHECK(logTable.ColumnHeader(0) == "Header1");
    CHECK(std::get<std::string>(logTable.ValueAt(0, 0)) == "value1");

    // Create new test data to update with
    const std::string newTestFileText = "newfile1\nnewfile2";
    auto newSource = IndexedMemorySource(newTestFileText, "new_log_file.json");
    FileLineSource *newSourcePtr = newSource.get();

    // Create new log lines with new keys
    KeyIndex newKeys;
    std::vector<LogLine> newLines;
    newLines.push_back(MakeLine(Fields{{"key2", std::string("value2")}}, newKeys, *newSourcePtr, 0));

    LogData newData(std::move(newSource), std::move(newLines), std::move(newKeys));

    // Append the new data
    AppendData(logTable, std::move(newData));
    logTable.ApplyColumnMoves(logTable.FinishTypeDetection().columnMoves);

    // The table holds the appended data.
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
    CHECK(line0.Source()->Path() == "log_file.json");
    CHECK(line1.LineId() == 0);
    CHECK(line1.Source()->RawLine(line1.LineId()) == "newfile1");
    CHECK(line1.Source()->Path() == "new_log_file.json");
}

TEST_CASE("LogTable::Reset preserves the column layout", "[log_table]")
{
    // Reset drops the rows but keeps the layout, which a loaded configuration relies on.
    const std::string testFileText = "line1\nline2";
    auto source = IndexedMemorySource(testFileText);
    FileLineSource *sourcePtr = source.get();

    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    testLines.push_back(MakeLine(Fields{{"key1", std::string("value1")}}, testKeys, *sourcePtr, 0));
    testLines.push_back(MakeLine(Fields{{"key2", std::string("value2")}}, testKeys, *sourcePtr, 1));
    LogData logData(std::move(source), std::move(testLines), std::move(testKeys));

    LogConfiguration logConfiguration;
    logConfiguration.columns.push_back(
        {.header = "CustomA", .keys = {"key1"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    logConfiguration.columns.push_back(
        {.header = "CustomB", .keys = {"key2"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout manager(logConfiguration.columns);

    LogTable logTable = TableFromData(std::move(logData), std::move(manager));
    REQUIRE(logTable.RowCount() == 2);
    REQUIRE(logTable.ColumnCount() == 2);

    logTable.Reset();

    CHECK(logTable.RowCount() == 0);
    REQUIRE(logTable.ColumnCount() == 2);
    CHECK(logTable.ColumnHeader(0) == "CustomA");
    CHECK(logTable.ColumnHeader(1) == "CustomB");
}

TEST_CASE("A batch without new keys adds no columns", "[log_table]")
{
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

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
    // Rewritten columns are not checked: both columns are promoted to enumerations after the second row, which rewrites
    // them.
}

TEST_CASE("A batch with new keys adds columns at the end", "[log_table]")
{
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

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
    // Rewritten columns are not checked: alpha is promoted at the second row, which rewrites it.
}

TEST_CASE("LogTable::ApplyColumnMoves moves a new time column to the front", "[log_table]")
{
    InitializeTimezoneData();

    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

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

TEST_CASE("A batch of empty rows is accepted", "[log_table]")
{
    TableWithSource fixture;
    LogTable &table = fixture.table;

    RowBatch errorOnly;
    errorOnly.firstLineNumber = 1;
    errorOnly.errors.push_back(ParseError{.firstLine = 1, .lastLine = 1, .message = "Something went wrong"});
    LogTable::AppendBatchResult appendResult1;
    REQUIRE_NOTHROW(appendResult1 = table.AppendBatch(std::move(errorOnly)));

    CHECK(table.RowCount() == 0);
    CHECK_FALSE(RewrittenColumns(appendResult1).has_value());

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

/**
 * Appending may add columns at the end and must never reorder them or insert one between them. A view relies on this to
 * add columns without losing its indexes.
 */
TEST_CASE("LogTable column to KeyId cache is append-only across appended data and AppendBatch", "[log_table]")
{
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();

    // Every header seen so far must keep its index after each append.
    std::vector<std::string> pinnedHeaders;

    const auto pinAndCheck = [&](LogTable &t) {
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

/** The same for a further source added to a table with rows. There is no timestamp key, so that no column moves. */
TEST_CASE("Appending data is append-only for non-timestamp keys", "[log_table]")
{
    const std::string fileAText = "a1\n";
    auto sourceA = IndexedMemorySource(fileAText);
    FileLineSource *sourceAPtr = sourceA.get();

    KeyIndex keysA;
    std::vector<LogLine> linesA;
    linesA.push_back(
        MakeLine(Fields{{"alpha", std::string("a1")}, {"beta", std::string("b1")}}, keysA, *sourceAPtr, 0)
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

    LogTable table = TableFromData(std::move(dataA), std::move(mgr));
    REQUIRE(table.ColumnCount() == 2);
    REQUIRE(table.ColumnHeader(0) == "alpha");
    REQUIRE(table.ColumnHeader(1) == "beta");

    // One new key, which lands after alpha and beta.
    const std::string fileBText = "b1\n";
    auto sourceB = IndexedMemorySource(fileBText);
    FileLineSource *sourceBPtr = sourceB.get();

    KeyIndex keysB;
    std::vector<LogLine> linesB;
    linesB.push_back(
        MakeLine(Fields{{"alpha", std::string("a2")}, {"gamma", std::string("g1")}}, keysB, *sourceBPtr, 0)
    );

    LogData dataB(std::move(sourceB), std::move(linesB), std::move(keysB));
    AppendData(table, std::move(dataB));
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);

    REQUIRE(table.ColumnCount() == 3);
    CHECK(table.ColumnHeader(0) == "alpha");
    CHECK(table.ColumnHeader(1) == "beta");
    CHECK(table.ColumnHeader(2) == "gamma");

    // Another new key, at the end again.
    const std::string fileCText = "c1\n";
    auto sourceC = IndexedMemorySource(fileCText);
    FileLineSource *sourceCPtr = sourceC.get();

    KeyIndex keysC;
    std::vector<LogLine> linesC;
    linesC.push_back(
        MakeLine(Fields{{"beta", std::string("b3")}, {"delta", std::string("d1")}}, keysC, *sourceCPtr, 0)
    );

    LogData dataC(std::move(sourceC), std::move(linesC), std::move(keysC));
    AppendData(table, std::move(dataC));
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);

    REQUIRE(table.ColumnCount() == 4);
    CHECK(table.ColumnHeader(0) == "alpha");
    CHECK(table.ColumnHeader(1) == "beta");
    CHECK(table.ColumnHeader(2) == "gamma");
    CHECK(table.ColumnHeader(3) == "delta");
}

TEST_CASE("A new time column is converted in the rows appended before it", "[log_table]")
{
    InitializeTimezoneData();

    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    // The first batch has no timestamp column.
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
    // msg is promoted during this batch too, which rewrites column 0. The second batch is where the timestamp is
    // converted.

    // The second batch brings the key timestamp, which gives a new Time column at the end. The parser did not know the
    // column, so the table has to convert the rows that are already there and the new one.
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

    // The third row is converted and the first two have no timestamp.
    const LogValue thirdRowTimestamp = table.ValueAt(2, 1);
    CHECK(std::holds_alternative<TimeStamp>(thirdRowTimestamp));

    // The parser still does not know the column, so each later batch arrives with text and the table converts just the
    // new rows. It reports no rewritten columns, because those rows are not in a view yet.
    const auto appendResult3 = table.AppendBatch(BuildRowBatch(
        keys,
        *sourcePtr,
        {{{"msg", std::string("fourth")}, {"timestamp", std::string("2024-01-15T12:34:57")}}},
        keys.Size(),
        4
    ));
    CHECK_FALSE(RewrittenColumns(appendResult3).has_value());
    const LogValue fourthRowTimestamp = table.ValueAt(3, 1);
    CHECK(std::holds_alternative<TimeStamp>(fourthRowTimestamp));

    // The same for a batch of several rows.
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
    CHECK_FALSE(RewrittenColumns(appendResult4).has_value());
    CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(4, 1)));
    CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(5, 1)));
}

/**
 * The parser lists the time keys that it converted itself. The table must not convert those columns again, which would
 * walk every row and build an error message for each.
 */
TEST_CASE("Time columns that the parser converted are not converted again", "[log_table]")
{
    InitializeTimezoneData();

    LogConfiguration cfg;
    cfg.columns.push_back({
        .header = "timestamp",
        .keys = {"timestamp"},
        .printFormat = "%F %H:%M:%S",
        .type = ColumnType::Time,
        .parseFormats = {"%FT%T", "%F %T"},
    });
    cfg.columns.push_back({
        .header = "msg",
        .keys = {"msg"},
        .printFormat = "{}",
        .type = ColumnType::Any,
        .parseFormats = {},
        .visible = true,
        .levelMapping = {},
        .autoDetect = false,
    });

    TableWithSource fixture(cfg.columns);
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    // The parser adds the key of the time column to the index, not the table.
    KeyIndex &keys = table.Keys();
    const size_t keyCountBefore = keys.Size();
    const KeyId timestampId = keys.GetOrInsert("timestamp");
    REQUIRE(timestampId != INVALID_KEY_ID);

    // Lines as the parser gives them: converted timestamps and both keys new.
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

    // The parser converted the column, so no column is reported as rewritten.
    CHECK_FALSE(RewrittenColumns(appendResult5).has_value());

    // The values are read through the column key ids.
    CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(0, 0)));
    CHECK(std::get<TimeStamp>(table.ValueAt(0, 0)) == ts);
    CHECK(std::get<std::string>(table.ValueAt(0, 1)) == "hello");

    // A later batch leaves the time column alone too.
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
    CHECK_FALSE(RewrittenColumns(appendResult6).has_value());
    CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(2, 0)));
}

/** Only a batch with new keys has to look up the key ids of the columns. */
TEST_CASE("A batch without new keys looks up no column keys", "[log_table]")
{
    constexpr int KEY_COUNT = 100;
    constexpr int BATCHES = 1'000;

    // One column with many keys and batches without new keys.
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

    TableWithSource fixture(cfg.columns);
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    // Every key is in the index up front, so no batch brings a new one.
    KeyIndex &keys = table.Keys();
    for (int i = 0; i < KEY_COUNT; ++i)
    {
        static_cast<void>(keys.GetOrInsert("k" + std::to_string(i)));
    }

    for (int batchIdx = 0; batchIdx < BATCHES; ++batchIdx)
    {
        RowBatch batch;
        batch.firstLineNumber = static_cast<size_t>(batchIdx) + 1u;
        batch.lines.push_back(MakeLine({{"k0", std::string("steady")}}, keys, *sourcePtr));
        REQUIRE(batch.newKeys.empty());
        AppendFixtureBatch(table, std::move(batch));
    }

    CHECK(table.RowCount() == static_cast<size_t>(BATCHES));

    // The rows arrived and no column was added.
    CHECK(table.RowCount() == static_cast<size_t>(BATCHES));
    CHECK(table.ColumnCount() == 1);
}

/**
 * A column is looked up again only when one of its keys is new. The column Untouched has 50 keys and shares none with
 * the batch, so its keys must not be searched.
 */
TEST_CASE("A new key looks up only the columns that name it", "[log_table]")
{
    constexpr int UNTOUCHED_KEY_COUNT = 50;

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

    TableWithSource fixture(cfg.columns);
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    // Every key of the columns but k0_new is in the index before the source is added.
    KeyIndex &keys = table.Keys();
    static_cast<void>(keys.GetOrInsert("k0"));
    for (int i = 0; i < UNTOUCHED_KEY_COUNT; ++i)
    {
        static_cast<void>(keys.GetOrInsert("u" + std::to_string(i)));
    }

    // The new key belongs to the column Touched only.
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"k0_new"};
    batch.lines.push_back(MakeLine({{"k0_new", std::string("hello")}}, keys, *sourcePtr));
    AppendFixtureBatch(table, std::move(batch));

    CHECK(table.RowCount() == 1);
    CHECK(table.ColumnCount() == 2);
}

/**
 * Eviction drops the oldest rows of a stream. The first section feeds 5000 lines into a table that holds at most 1000.
 * The other ones cover a batch that alone is over the limit and counts past the number of rows.
 */
TEST_CASE("LogTable::EvictPrefixRows trims oldest stream rows in source order", "[log_table]")
{
    auto streamSource = std::make_unique<StreamLineSource>(std::filesystem::path("<test>"));
    StreamLineSource &streamSourceRef = *streamSource;
    LogTable table;
    table.AddSource(std::move(streamSource));

    KeyIndex &keys = table.Keys();
    const KeyId valueKey = keys.GetOrInsert("value");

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

        // Rows past the limit are evicted after each append, as the application does.
        if (table.RowCount() > CAP)
        {
            table.EvictPrefixRows(table.RowCount() - CAP);
        }
        REQUIRE(table.RowCount() <= CAP);
    }

    REQUIRE(table.RowCount() == CAP);
    // The first row that is left is row 4001 and the last one is row 5000.
    const auto firstValue = std::get<int64_t>(table.ValueAt(0, 0));
    const auto lastValue = std::get<int64_t>(table.ValueAt(CAP - 1, 0));
    CHECK(std::cmp_equal(firstValue, TOTAL_LINES - CAP + 1));
    CHECK(std::cmp_equal(lastValue, TOTAL_LINES));
}

namespace
{

/** A table with a file of two rows, then two streams of three rows each, in that order. */
struct FileAndTwoStreams
{
    LogTable table;
    StreamLineSource *first = nullptr;
    StreamLineSource *second = nullptr;

    FileAndTwoStreams()
    {
        auto fileSource = MemorySource("", "file_and_two_streams.json");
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

TEST_CASE("LogData::StreamSources lists the stream sources and no file", "[log_table]")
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

    LogTable table;
    table.SetTimeSettings(settings);
    table.AddSource(MemorySource(""));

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

TEST_CASE("LogTable::EvictPrefixRows trims only the stream that owns the evicted rows", "[log_table]")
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
        // The appends wait for the scope to end. The sleep shows that none happens meanwhile.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(appended.load() == 0);
    }
    for (std::thread &writer : writers)
    {
        writer.join();
    }
    CHECK(appended.load() == 2);
}

TEST_CASE("LogTable::EvictPrefixRows handles a giant single-batch overflow", "[log_table]")
{
    auto streamSource = std::make_unique<StreamLineSource>(std::filesystem::path("<test>"));
    StreamLineSource &streamSourceRef = *streamSource;
    LogTable table;
    table.AddSource(std::move(streamSource));

    KeyIndex &keys = table.Keys();
    const KeyId valueKey = keys.GetOrInsert("value");

    constexpr size_t CAP = 1000;
    constexpr size_t GIANT_BATCH = 2000;

    // The application drops the head of a batch that is over the limit before it appends it. The source counts the
    // dropped lines too, so that the line ids match.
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

TEST_CASE("LogTable::EvictPrefixRows is a no-op for count == 0 and clears for count >= RowCount", "[log_table]")
{
    LogTable table;
    auto streamSource = std::make_unique<StreamLineSource>(std::filesystem::path("synthetic"));
    StreamLineSource &streamSourceRef = *streamSource;
    table.AddSource(std::move(streamSource));

    KeyIndex &keys = table.Keys();
    const KeyId valueKey = keys.GetOrInsert("value");

    AppendFixtureBatch(table, MakeStreamBatch(streamSourceRef, valueKey, 1, 5, /*declareNewKey=*/true));
    REQUIRE(table.RowCount() == 5);

    // count == 0: documented well-defined behaviour (no rows removed).
    table.EvictPrefixRows(0);
    REQUIRE(table.RowCount() == 5);
    CHECK(std::get<int64_t>(table.ValueAt(0, 0)) == int64_t{1});

    // count == RowCount: documented to clear every row in source order.
    table.EvictPrefixRows(5);
    CHECK(table.RowCount() == 0);

    // A count past the number of rows clears the table. The source has dropped lines 1 to 5, so the next line id is 6.
    AppendFixtureBatch(table, MakeStreamBatch(streamSourceRef, valueKey, 6, 3, /*declareNewKey=*/false));
    REQUIRE(table.RowCount() == 3);
    table.EvictPrefixRows(99);
    CHECK(table.RowCount() == 0);
}

/**
 * AddSource appends a further file to a table that is filled already. It keeps the rows and the key index, and the line
 * offsets of later batches go to the new source.
 */
TEST_CASE("AddSource keeps the rows and routes new lines to the last source", "[log_table]")
{
    const std::string fileAText = "alpha\nbeta\n";
    const std::string fileBText = "gamma\ndelta\n";

    auto sourceA = MemorySource(fileAText);
    FileLineSource *sourceAPtr = sourceA.get();

    LogTable table;
    table.AddSource(std::move(sourceA));
    KeyIndex &keys = table.Keys();

    // One row with two new keys and no line offsets. The offsets of the next batch are what is tested.
    RowBatch batchA;
    batchA.firstLineNumber = 1;
    batchA.lines.push_back(MakeLine({{"key1", std::string("a1")}, {"key2", std::string("a2")}}, keys, *sourceAPtr));
    batchA.newKeys.emplace_back("key1");
    batchA.newKeys.emplace_back("key2");
    AppendFixtureBatch(table, std::move(batchA));

    const KeyId k1 = keys.Find("key1");
    const KeyId k2 = keys.Find("key2");
    REQUIRE(k1 != INVALID_KEY_ID);
    REQUIRE(k2 != INVALID_KEY_ID);

    REQUIRE(table.RowCount() == 1);
    REQUIRE(table.Data().Sources().size() == 1);
    REQUIRE(table.Data().Sources().front().get() == sourceAPtr);

    const size_t fileAOffsetCountBefore = sourceAPtr->LineCount();

    // A second file. The rows, the keys and the column cache stay.
    auto sourceB = MemorySource(fileBText);
    FileLineSource *sourceBPtr = sourceB.get();

    table.AddSource(std::move(sourceB));

    CHECK(table.RowCount() == 1);
    REQUIRE(table.Data().Sources().size() == 2);
    CHECK(table.Data().Sources().front().get() == sourceAPtr);
    CHECK(table.Data().Sources().back().get() == sourceBPtr);

    // KeyIndex survived -- the same KeyIds reused below.
    CHECK(keys.Find("key1") == k1);
    CHECK(keys.Find("key2") == k2);

    // The second batch uses the same keys and brings a line offset for the second file.
    RowBatch batchB;
    batchB.firstLineNumber = 1;
    batchB.lines.push_back(MakeLine({{"key1", std::string("b1")}, {"key2", std::string("b2")}}, keys, *sourceBPtr));
    // A new line source starts with offset 0, so any larger one shows where it went.
    batchB.localLineOffsets = {6};
    AppendFixtureBatch(table, std::move(batchB));

    CHECK(table.RowCount() == 2);
    CHECK(table.ColumnCount() == 2);

    // The offset went to the second file only.
    CHECK(sourceAPtr->LineCount() == fileAOffsetCountBefore);
    CHECK(sourceBPtr->LineCount() == 1);

    // Cross-file row resolution: row 0 came from fileA, row 1 from fileB.
    const auto &line0 = table.Data().Lines()[0];
    const auto &line1 = table.Data().Lines()[1];
    CHECK(line0.Source() == sourceAPtr);
    CHECK(line1.Source() == sourceBPtr);
}

TEST_CASE("Leaving the Time type clears the time formats", "[log_table]")
{
    // A Time column has time formats. Another type would print such a format as literal text, so the change of type has
    // to clear it.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // A column pinned to Time, so that it gets the default time formats.
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys.emplace_back("value");
    batch.lines.push_back(MakeLine({{"value", LogValue{std::string("not a timestamp")}}}, keys, *sourcePtr));
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);

    table.SetColumnType(0, ColumnType::Time, false);
    {
        const auto &col = table.Layout().Columns()[0];
        CHECK(col.type == ColumnType::Time);
        CHECK(col.printFormat == "%F %H:%M:%S"); // the fmt format "{}" of the Any column is replaced
        CHECK_FALSE(col.parseFormats.empty());   // seeded default
    }

    // No time format may stay on the Integer column.
    table.SetColumnType(0, ColumnType::Integer, false);
    {
        const auto &col = table.Layout().Columns()[0];
        CHECK(col.type == ColumnType::Integer);
        CHECK(col.printFormat == "{}");
        CHECK(col.parseFormats.empty());
    }
}

TEST_CASE("A demotion by a user type change is not reported by the next AppendBatch", "[log_table]")
{
    // A demotion that SetColumnType makes is announced by the application, so the next batch must not report it again.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // The stream detection promotes the column category.
    const auto appendResult12 = table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "category", {"a", "b"}, 1, 2, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    // The streaming detector left the demote vector clean.
    CHECK(std::ranges::none_of(appendResult12.events, [](const ColumnEvent &event) {
        return event.kind == ColumnEvent::Kind::EnumDemoted;
    }));

    // The user picks String, which demotes the column.
    table.SetColumnType(0, ColumnType::String, false);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    CHECK(std::ranges::none_of(table.AppendBatch(RowBatch{}).events, [](const ColumnEvent &event) {
        return event.kind == ColumnEvent::Kind::EnumDemoted;
    }));
}

TEST_CASE("Auto-detect turns a pinned Integer column of names into an enumeration", "[log_table]")
{
    // A file that is loaded completely gets no more batches, so choosing Auto-detect has to run the detection over the
    // rows that are there.
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    const std::vector<std::string> values = {"alpha", "beta", "alpha", "gamma", "beta", "alpha"};
    testLines.reserve(values.size());
    for (size_t i = 0; i < values.size(); ++i)
    {
        testLines.push_back(MakeLine(Fields{{"tier", values[i]}}, testKeys, *sourcePtr, i));
    }
    LogData logData(std::move(source), std::move(testLines), std::move(testKeys));

    LogConfiguration cfg;
    cfg.columns.push_back({
        .header = "tier",
        .keys = {"tier"},
        .printFormat = "{}",
        // Pin to a wrong terminal type so the auto-detector is OFF.
        .type = ColumnType::Integer,
        .parseFormats = {},
        .autoDetect = false,
    });
    ColumnLayout manager(cfg.columns);

    LogTable table = TableFromData(std::move(logData), std::move(manager));
    REQUIRE(table.RowCount() == values.size());
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Integer);

    // Any with auto-detection is what the column editor sets for Auto-detect.
    const auto resolved = table.SetColumnType(0, ColumnType::Any, true);
    REQUIRE(table.Layout().Columns()[0].autoDetect);

    CHECK(resolved == ColumnType::Enumeration);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    // The rows are encoded, not only the type of the column changed.
    const KeyId tierKey = table.Keys().Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tierKey).has_value());
    }
}

TEST_CASE("Auto-detect turns a pinned String column of numbers into Integer", "[log_table]")
{
    // The same for numbers. There are no strings, so the numbers decide the type.
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    testLines.reserve(32);
    for (int64_t i = 0; i < 32; ++i)
    {
        testLines.push_back(MakeLine(Fields{{"count", i}}, testKeys, *sourcePtr, static_cast<size_t>(i)));
    }
    LogData logData(std::move(source), std::move(testLines), std::move(testKeys));

    LogConfiguration cfg;
    cfg.columns.push_back({
        .header = "count",
        .keys = {"count"},
        .printFormat = "{}",
        .type = ColumnType::String,
        .parseFormats = {},
        .autoDetect = false,
    });
    ColumnLayout manager(cfg.columns);

    LogTable table = TableFromData(std::move(logData), std::move(manager));
    REQUIRE(table.RowCount() == 32);

    const auto resolved = table.SetColumnType(0, ColumnType::Any, true);

    CHECK(resolved == ColumnType::Integer);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Integer);
}

TEST_CASE("Auto-detect on an empty table leaves the column undecided", "[log_table]")
{
    // Without rows there is nothing to decide from. A later batch or load detects the type.
    ColumnLayout layout;
    layout.AppendKeys({"only_key"});
    LogTable table(std::move(layout));
    REQUIRE(table.Layout().Columns().size() == 1);

    const auto resolved = table.SetColumnType(0, ColumnType::Any, true);

    CHECK(resolved == ColumnType::Any);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    CHECK(table.Layout().Columns()[0].autoDetect);
}

TEST_CASE("A layout with fewer columns shrinks the column key ids", "[log_table]")
{
    // SetLayout has to rebuild the column key ids for the new columns, also when there are fewer of them.
    LogTable table;

    // Three columns, so three cached key ids.
    LogConfiguration big;
    big.columns.push_back({.header = "A", .keys = {"a"}, .printFormat = "{}", .type = ColumnType::Any});
    big.columns.push_back({.header = "B", .keys = {"b"}, .printFormat = "{}", .type = ColumnType::Any});
    big.columns.push_back({.header = "C", .keys = {"c"}, .printFormat = "{}", .type = ColumnType::Any});
    const test_common::TempDir cfgDir("log_table_reload");
    const std::filesystem::path cfgFileBigPath =
        cfgDir.Write("test_reload_big.json", SerializeConfiguration(big, SaveScope::Full));
    table.SetLayout(ColumnLayout(LoadConfiguration(cfgFileBigPath).columns));
    REQUIRE(table.Layout().Columns().size() == 3);

    // A layout with fewer columns.
    LogConfiguration small;
    small.columns.push_back({.header = "Z", .keys = {"z"}, .printFormat = "{}", .type = ColumnType::Any});
    const std::filesystem::path cfgFileSmallPath =
        cfgDir.Write("test_reload_small.json", SerializeConfiguration(small, SaveScope::Full));
    table.SetLayout(ColumnLayout(LoadConfiguration(cfgFileSmallPath).columns));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].header == "Z");
    // The column count is what shows from outside that the cache followed.
    CHECK(table.ColumnCount() == 1);
}

TEST_CASE("LogTable::SetColumnType keeps the layout and the rows in step", "[log_table]")
{
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value :
         {"2026-01-02T03:04:05", "2026-01-02T03:04:06", "2026-01-02T03:04:05", "2026-01-02T03:04:06"})
    {
        lines.push_back(MakeLine({{"seen", std::string(value)}}, keys, *sourcePtr));
    }
    LogTable table =
        TableFromData(LogData(std::move(source), std::move(lines), std::move(keys)), MakeUnknownColumnManager("seen"));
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

TEST_CASE("LogTable::SetColumnType leaves a column in place when detection makes it a Level column", "[log_table]")
{
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *level : {"info", "warn", "error", "info"})
    {
        lines.push_back(MakeLine(
            {{"msg", std::string("hello")}, {"host", std::string("a")}, {"level", std::string(level)}}, keys, *sourcePtr
        ));
    }
    LogConfiguration cfg;
    for (const char *key : {"msg", "host", "level"})
    {
        cfg.columns.push_back(
            {.header = key, .keys = {key}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
        );
    }
    LogTable table =
        TableFromData(LogData(std::move(source), std::move(lines), std::move(keys)), ColumnLayout(cfg.columns));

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

TEST_CASE("Evicting rows trims each source by its own line ids", "[log_table]")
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

TEST_CASE("Evicting a prefix that spans two sources keeps the bytes of the rows that remain", "[log_table]")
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

TEST_CASE("Setting a column to Level by hand gives its cells levels", "[log_table]")
{
    TableWithSource fixture(
        {{.header = "state", .keys = {"state"}, .printFormat = "{}", .type = ColumnType::String, .parseFormats = {}}}
    );
    LogTable &table = fixture.table;
    AppendFixtureBatch(
        table, BuildEnumBatch(table.Keys(), *fixture.source, "state", {"info", "error", "later"}, 1, 3, true)
    );
    REQUIRE(table.RowCount() == 3);
    CHECK_FALSE(table.LevelAt(0, 0).has_value());

    CHECK(table.SetColumnType(0, ColumnType::Level, false) == ColumnType::Level);

    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Error);
    CHECK_FALSE(table.LevelAt(2, 0).has_value());
    CHECK(table.FormattedValueAt(2, 0) == "later");
}

TEST_CASE("A column with too many values for an enumeration becomes a String column", "[log_table]")
{
    ColumnLayout layout;
    layout.SetColumns(
        {{.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::String, .parseFormats = {}}}
    );
    LogTable table(layout);
    // The limit has to be set before the source is added.
    table.SetEnumValueCap(4);
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();
    table.AddSource(std::move(source));
    const std::vector<std::string> values = {"a", "b", "c", "d", "e", "f"};
    AppendFixtureBatch(table, BuildEnumBatch(table.Keys(), *sourcePtr, "tag", values, 1, values.size(), true));

    CHECK(table.SetColumnType(0, ColumnType::Enumeration, false) == ColumnType::String);

    CHECK(table.ResolveEnumColumn(0).dictionary == nullptr);
    REQUIRE(table.RowCount() == values.size());
    for (size_t row = 0; row < values.size(); ++row)
    {
        CHECK(table.FormattedValueAt(row, 0) == values[row]);
    }
}

TEST_CASE("Changing a Level column to Enumeration and back keeps every value", "[log_table]")
{
    TableWithSource fixture(
        {{.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Level, .parseFormats = {}}}
    );
    LogTable &table = fixture.table;
    const std::vector<std::string> values = {"info", "error", "qux"};
    AppendFixtureBatch(table, BuildEnumBatch(table.Keys(), *fixture.source, "level", values, 1, values.size(), true));
    REQUIRE(table.RowCount() == values.size());

    for (const ColumnType type : {ColumnType::Enumeration, ColumnType::Level})
    {
        CHECK(table.SetColumnType(0, type, false) == type);
        for (size_t row = 0; row < values.size(); ++row)
        {
            CHECK(table.FormattedValueAt(row, 0) == values[row]);
        }
    }
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Error);
    CHECK_FALSE(table.LevelAt(2, 0).has_value());
}

TEST_CASE("A column that does not exist is left alone", "[log_table]")
{
    TableWithSource fixture(
        {{.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::String, .parseFormats = {}}}
    );
    LogTable &table = fixture.table;
    AppendFixtureBatch(table, BuildEnumBatch(table.Keys(), *fixture.source, "tag", {"a"}, 1, 1, true));
    REQUIRE(table.ColumnCount() == 1);
    constexpr size_t MISSING = 7;

    table.SetColumnHeader(MISSING, "other");
    table.SetColumnVisible(MISSING, false);
    CHECK(table.SetColumnType(MISSING, ColumnType::Level, false) == ColumnType::Any);

    CHECK(table.ColumnCount() == 1);
    CHECK(table.ColumnHeader(0) == "tag");
    CHECK(table.Layout().Columns()[0].visible);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    CHECK(table.ResolveEnumColumn(MISSING).dictionary == nullptr);
    CHECK(table.ComputeColumnTypeHealth(MISSING).matchingSlots == 0);
    CHECK_FALSE(table.IsAwaitingDetection(MISSING));
    CHECK(std::holds_alternative<std::monostate>(table.ValueAt(0, MISSING)));
    CHECK(table.FormattedValueAt(0, MISSING).empty());
    CHECK(table.LevelRankCache(MISSING) == nullptr);
    CHECK_FALSE(table.LevelAt(0, MISSING).has_value());
}

TEST_CASE("A level column without keys has no level ranks", "[log_table]")
{
    ColumnLayout layout;
    layout.SetColumns({{.header = "level", .keys = {}, .printFormat = "{}", .type = ColumnType::Level}});
    const LogTable table = TableFromData(LogData{}, std::move(layout));

    CHECK(table.LevelRankCache(0) == nullptr);
}
