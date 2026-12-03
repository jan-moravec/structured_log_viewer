#include "common.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/log_line_debug.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib;

namespace
{

[[nodiscard]] std::string JsonRows(int count, int first = 0)
{
    std::string bytes;
    for (int i = first; i < first + count; ++i)
    {
        bytes += R"({"timestamp":"2026-01-01T00:00:)" + std::string(i < 10 ? "0" : "") + std::to_string(i % 60) +
                 R"(Z","level":"info","n":)" + std::to_string(i) + "}\n";
    }
    return bytes;
}

[[nodiscard]] std::string LogfmtWithContinuations()
{
    std::string bytes;
    for (int i = 0; i < 30; ++i)
    {
        bytes += "level=info n=" + std::to_string(i) + " msg=\"row " + std::to_string(i) + "\"\n";
        if (i % 4 == 0)
        {
            bytes += "  continuation of " + std::to_string(i) + "\n\n  and more\n";
        }
    }
    return bytes;
}

[[nodiscard]] std::unique_ptr<FileLineSource> FileSourceOf(const TestLogFile &file, const std::string &bytes)
{
    file.Write(bytes);
    return file.CreateFileLineSource();
}

// Parses bytes into the table as a stream read in chunks of 4 KiB.
ParseOutcome ParseStreamInto(LogTable &table, const loglib::FormatSpec &format, const std::string &bytes)
{
    InMemoryBytesProducer producer(bytes, 4096);
    return ParseIntoTable(
        table, producer, std::make_unique<StreamLineSource>("memory.log"), format, ParserOptionsFor(table)
    );
}

[[nodiscard]] std::string LineOf(const std::string &bytes, size_t index)
{
    size_t start = 0;
    for (size_t i = 0; i < index; ++i)
    {
        start = bytes.find('\n', start) + 1;
    }
    return bytes.substr(start, bytes.find('\n', start) - start);
}

[[nodiscard]] std::vector<std::string> HeadersOf(const LogTable &table)
{
    std::vector<std::string> headers;
    headers.reserve(table.ColumnCount());
    for (size_t column = 0; column < table.ColumnCount(); ++column)
    {
        headers.push_back(table.GetHeader(column));
    }
    return headers;
}

} // namespace

TEST_CASE("ParseIntoTable loads one file into a typed table", "[table_loader]")
{
    const TestLogFile file("table_loader_one.jsonl");
    LogTable table;

    const loglib::FormatSpec format = JsonSpec();
    const ParseOutcome outcome =
        ParseIntoTable(table, FileSourceOf(file, JsonRows(5)), format, ParserOptionsFor(table));
    table.ApplyPlacements(table.FinishTypeDetection().placements);

    CHECK(outcome.errors.empty());
    CHECK_FALSE(outcome.cancelled);
    CHECK(outcome.linesConsumed == 5);
    REQUIRE(table.RowCount() == 5);
    REQUIRE(table.ColumnCount() == 3);
    // A time column moves to the front, the others follow the file.
    CHECK(HeadersOf(table) == std::vector<std::string>{"timestamp", "level", "n"});
    CHECK(table.Layout().Columns()[0].type == ColumnType::Time);
    CHECK(std::holds_alternative<TimeStamp>(table.GetValue(0, 0)));
    CHECK(table.GetFormattedValue(3, 2) == "3");
}

TEST_CASE("ParseIntoTable appends later sources to the first", "[table_loader]")
{
    const TestLogFile first("table_loader_first.jsonl");
    const TestLogFile second("table_loader_second.jsonl");
    LogTable table;
    const loglib::FormatSpec format = JsonSpec();

    const ParseOutcome one = ParseIntoTable(table, FileSourceOf(first, JsonRows(3)), format, ParserOptionsFor(table));
    const ParseOutcome two =
        ParseIntoTable(table, FileSourceOf(second, JsonRows(4, 3)), format, ParserOptionsFor(table));
    table.ApplyPlacements(table.FinishTypeDetection().placements);

    CHECK(one.linesConsumed == 3);
    CHECK(two.linesConsumed == 4);
    REQUIRE(table.RowCount() == 7);
    REQUIRE(table.Data().Sources().size() == 2);

    const auto &lines = table.Data().Lines();
    CHECK(lines[0].Source() == table.Data().Sources()[0].get());
    CHECK(lines[3].Source() == table.Data().Sources()[1].get());
    // Line ids count per source.
    CHECK(lines[0].LineId() == 0);
    CHECK(lines[3].LineId() == 0);
    CHECK(lines[6].LineId() == 3);
    // The first source stays readable after the second one was added.
    CHECK(lines[1].Source()->RawLine(lines[1].LineId()) == LineOf(JsonRows(3), 1));
    CHECK(table.GetFormattedValue(6, 2) == "6");
}

TEST_CASE("LinesConsumed counts physical lines the same for a file and a stream", "[table_loader][lines]")
{
    const loglib::FormatSpec json = JsonSpec();
    const loglib::FormatSpec logfmt = LogfmtSpec();

    struct Case
    {
        const loglib::FormatSpec *format;
        std::string bytes;
        std::uint64_t lines;
        size_t errors;
    };
    const std::vector<Case> cases = {
        {.format = &json, .bytes = JsonRows(3), .lines = 3, .errors = 0},
        {.format = &json, .bytes = JsonRows(3) + "not json\n\n", .lines = 5, .errors = 1},
        {.format = &json, .bytes = "", .lines = 0, .errors = 0},
        {.format = &logfmt, .bytes = LogfmtWithContinuations(), .lines = 54, .errors = 0},
    };

    for (const Case &testCase : cases)
    {
        INFO("bytes: " << testCase.bytes.substr(0, 40));
        {
            const TestLogFile file("table_loader_lines.log");
            LogTable table;
            const ParseOutcome outcome =
                ParseIntoTable(table, FileSourceOf(file, testCase.bytes), *testCase.format, ParserOptionsFor(table));
            CHECK(outcome.linesConsumed == testCase.lines);
            CHECK(outcome.errors.size() == testCase.errors);
        }
        {
            LogTable table;
            const ParseOutcome outcome = ParseStreamInto(table, *testCase.format, testCase.bytes);
            CHECK(outcome.linesConsumed == testCase.lines);
            CHECK(outcome.errors.size() == testCase.errors);
        }
    }
}

TEST_CASE("ParseIntoTable keeps the rows that arrived when the stop token fires", "[table_loader][cancel]")
{
    StopSource stopSource;
    stopSource.RequestStop();

    const TestLogFile file("table_loader_cancel.jsonl");
    LogTable table;
    const ParseOutcome outcome = ParseIntoTable(
        table, FileSourceOf(file, JsonRows(1000)), JsonSpec(), ParserOptionsFor(table, stopSource.GetToken())
    );

    CHECK(outcome.cancelled);
    CHECK(table.RowCount() <= 1000);
    CHECK(table.Data().Sources().size() == 1);
}

TEST_CASE("ParseIntoTable passes on a failure and keeps the rows that arrived", "[table_loader][throw]")
{
    class FailingProducer final : public BytesProducer
    {
    public:
        std::size_t Read(std::span<char> buffer) override
        {
            if (mCalls++ == 0)
            {
                const std::string text = JsonRows(3);
                std::copy(text.begin(), text.end(), buffer.begin());
                return text.size();
            }
            throw std::runtime_error("producer failed");
        }
        void WaitForBytes(std::chrono::milliseconds /*timeout*/) override
        {
        }
        void Stop() noexcept override
        {
        }
        [[nodiscard]] bool IsClosed() const noexcept override
        {
            return false;
        }
        [[nodiscard]] std::string DisplayName() const override
        {
            return "failing";
        }

    private:
        int mCalls = 0;
    };

    LogTable table;
    auto producer = std::make_unique<FailingProducer>();
    auto source = std::make_unique<StreamLineSource>("memory.log");
    CHECK_THROWS_AS(
        ParseIntoTable(table, *producer, std::move(source), JsonSpec(), ParserOptionsFor(table)), std::runtime_error
    );
    CHECK(table.Data().Sources().size() == 1);
    // The record the parser still holds when it fails is dropped, so the table can hold fewer rows than were read.
    CHECK(table.RowCount() <= 3);
}

namespace
{

/** Forwards to a TableSink and records which thread each call ran on and whether two calls overlapped. */
class ThreadRecordingSink final : public ParseSink
{
public:
    explicit ThreadRecordingSink(LogTable &table)
        : mInner(table)
    {
    }

    KeyIndex &Keys() override
    {
        return mInner.Keys();
    }

    void OnStarted() override
    {
        Enter();
        mInner.OnStarted();
        Leave();
    }

    void OnBatch(RowBatch batch) override
    {
        Enter();
        mInner.OnBatch(std::move(batch));
        Leave();
    }

    void OnFinished(bool cancelled) override
    {
        Enter();
        mInner.OnFinished(cancelled);
        Leave();
    }

    [[nodiscard]] bool Overlapped() const
    {
        return mOverlapped;
    }

    [[nodiscard]] bool AllOn(std::thread::id id) const
    {
        return !mThreads.empty() && std::ranges::all_of(mThreads, [id](std::thread::id seen) { return seen == id; });
    }

private:
    void Enter()
    {
        if (mInCall.exchange(true))
        {
            mOverlapped = true;
        }
        mThreads.push_back(std::this_thread::get_id());
    }

    void Leave()
    {
        mInCall = false;
    }

    TableSink mInner;
    std::atomic<bool> mInCall{false};
    bool mOverlapped = false;
    std::vector<std::thread::id> mThreads;
};

} // namespace

TEST_CASE("The sink runs on the caller's thread for a stream and never overlaps for a file", "[table_loader][threads]")
{
    SECTION("stream")
    {
        LogTable table;
        InMemoryBytesProducer producer(JsonRows(500), 4096);
        auto source = std::make_unique<StreamLineSource>("memory.log");
        StreamLineSource &sourceRef = *source;
        table.AddSource(std::move(source));
        ThreadRecordingSink sink(table);
        ParseStream(producer, sourceRef, JsonSpec(), sink, ParserOptionsFor(table));
        CHECK(sink.AllOn(std::this_thread::get_id()));
        CHECK_FALSE(sink.Overlapped());
        CHECK(table.RowCount() == 500);
    }
    SECTION("file")
    {
        const TestLogFile file("table_loader_threads.jsonl");
        LogTable table;
        auto source = FileSourceOf(file, JsonRows(20'000));
        FileLineSource &sourceRef = *source;
        table.AddSource(std::move(source));
        ThreadRecordingSink sink(table);
        ParserOptions options = ParserOptionsFor(table);
        options.batchSizeBytes = 16 * 1024;
        ParseFile(sourceRef, JsonSpec(), sink, options);
        CHECK_FALSE(sink.Overlapped());
        CHECK(table.RowCount() == 20'000);
    }
}

namespace
{

/** Passes everything to a TableSink and keeps which time keys each batch claims to have converted. */
class ConvertedKeysSink final : public ParseSink
{
public:
    explicit ConvertedKeysSink(LogTable &table)
        : mInner(table)
    {
    }

    KeyIndex &Keys() override
    {
        return mInner.Keys();
    }

    void OnStarted() override
    {
        mInner.OnStarted();
    }

    void OnBatch(RowBatch batch) override
    {
        converted.push_back(batch.convertedTimeKeys);
        mInner.OnBatch(std::move(batch));
    }

    void OnFinished(bool cancelled) override
    {
        mInner.OnFinished(cancelled);
    }

    std::vector<std::vector<KeyId>> converted;

private:
    TableSink mInner;
};

} // namespace

TEST_CASE("A time key is converted by the parser in every batch", "[table_loader][time]")
{
    const TestLogFile file("table_loader_detected_time.jsonl");
    LogTable table;
    auto source = FileSourceOf(file, JsonRows(20'000));
    FileLineSource &sourceRef = *source;
    table.AddSource(std::move(source));
    ConvertedKeysSink sink(table);
    ParserOptions options = ParserOptionsFor(table);
    REQUIRE(options.columns.empty());
    options.batchSizeBytes = 16 * 1024;
    ParseFile(sourceRef, JsonSpec(), sink, options);
    table.ApplyPlacements(table.FinishTypeDetection().placements);

    REQUIRE(table.RowCount() == 20'000);
    REQUIRE(sink.converted.size() > 2);
    // The parser knows the key from the name alone, so every batch lists it, the first one included.
    for (const auto &keys : sink.converted)
    {
        CHECK(keys.size() == 1);
    }
    CHECK(table.Layout().Columns()[0].type == ColumnType::Time);
    for (const size_t row : {size_t{0}, size_t{1}, size_t{9'999}, size_t{19'999}})
    {
        CHECK(std::holds_alternative<TimeStamp>(table.GetValue(row, 0)));
    }
}

TEST_CASE("A time column without a year uses the table's reference time in every batch", "[table_loader][time]")
{
    // The parser converts every batch, with the reference time that the table was given.
    std::string bytes;
    for (int i = 0; i < 20'000; ++i)
    {
        bytes += R"({"ts":"Mar  1 10:00:00","n":)" + std::to_string(i) + "}\n";
    }
    const TestLogFile file("table_loader_detected_syslog_time.jsonl");
    LogTable table;
    table.SetTimeSettings({.referenceTime = std::chrono::sys_days{std::chrono::year{2020} / 6 / 15}});
    ParserOptions options = ParserOptionsFor(table);
    options.batchSizeBytes = 16 * 1024;
    const ParseOutcome outcome = ParseIntoTable(table, FileSourceOf(file, bytes), JsonSpec(), options);
    table.ApplyPlacements(table.FinishTypeDetection().placements);

    REQUIRE(outcome.errors.empty());
    REQUIRE(table.RowCount() == 20'000);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Time);
    const TimeStamp expected{std::chrono::sys_days{std::chrono::year{2020} / 3 / 1} + std::chrono::hours{10}};
    for (const size_t row : {size_t{0}, size_t{1}, size_t{9'999}, size_t{19'999}})
    {
        const LogValue value = table.GetValue(row, 0);
        REQUIRE(std::holds_alternative<TimeStamp>(value));
        CHECK(std::get<TimeStamp>(value) == expected);
    }
}

TEST_CASE("A large batch of enumeration values is encoded the same as a small one", "[table_loader][enum]")
{
    // One parsed batch holds all rows, so the encoding runs over a range that is long enough to use several threads.
    // New values appear late, among rows whose values the dictionary already knows.
    const std::vector<std::string> pool = {"info", "warn", "error", "debug", "trace"};
    std::string bytes;
    std::vector<std::string> expected;
    for (int i = 0; i < 20'000; ++i)
    {
        size_t known = 2;
        if (i >= 12'000)
        {
            known = 5;
        }
        else if (i >= 9'000)
        {
            known = 4;
        }
        else if (i >= 7'000)
        {
            known = 3;
        }
        const std::string &level = pool[static_cast<size_t>(i) % known];
        expected.push_back(level);
        bytes += R"({"level":")" + level + R"(","n":)" + std::to_string(i) + "}\n";
    }
    const TestLogFile file("table_loader_enum_large.jsonl");
    LogTable table;
    const ParseOutcome outcome = ParseIntoTable(table, FileSourceOf(file, bytes), JsonSpec(), ParserOptionsFor(table));
    table.ApplyPlacements(table.FinishTypeDetection().placements);

    REQUIRE(outcome.errors.empty());
    REQUIRE(table.RowCount() == expected.size());
    size_t levelColumn = table.ColumnCount();
    for (size_t column = 0; column < table.ColumnCount(); ++column)
    {
        if (table.GetHeader(column) == "level")
        {
            levelColumn = column;
        }
    }
    REQUIRE(levelColumn < table.ColumnCount());
    const ColumnType levelType = table.Layout().Columns()[levelColumn].type;
    CHECK((levelType == ColumnType::Enumeration || levelType == ColumnType::Level));
    for (size_t row = 0; row < expected.size(); ++row)
    {
        REQUIRE(table.GetFormattedValue(row, levelColumn) == expected[row]);
    }
}

TEST_CASE("A sink keeps the first parse errors and counts the rest", "[table_loader][errors]")
{
    const TestLogFile file("table_loader_many_errors.jsonl");
    std::string bytes = JsonRows(10);
    for (int i = 0; i < 2500; ++i)
    {
        bytes += "not json " + std::to_string(i) + "\n";
    }
    bytes += JsonRows(10, 10);
    LogTable table;
    const ParseOutcome outcome = ParseIntoTable(table, FileSourceOf(file, bytes), JsonSpec(), ParserOptionsFor(table));

    CHECK(table.RowCount() == 20);
    REQUIRE(outcome.errors.size() == MAX_STORED_PARSE_ERRORS + 1);
    CHECK(outcome.errors.back().message == "1500 more parse errors were not recorded.");
    CHECK(outcome.errorCount == 2500);
    CHECK(outcome.linesConsumed == 2520);
}

TEST_CASE("ParserOptionsFor carries the table's columns and zone", "[table_loader][options]")
{
    LogTable table;
    LogConfiguration configuration;
    configuration.columns.push_back({.header = "when", .keys = {"ts"}, .printFormat = "{}", .type = ColumnType::Time});
    table.SetLayout(loglib::ColumnLayout(configuration.columns));

    const StopSource stopSource;
    const ParserOptions options = ParserOptionsFor(table, stopSource.GetToken());
    REQUIRE(options.columns.size() == 1);
    CHECK(options.columns[0].keys == std::vector<std::string>{"ts"});
}

TEST_CASE("Rows of every parser resolve their keys through the table's KeyIndex after a move", "[table_loader][keys]")
{
    // A row stores key ids only. The names come from the index of the table that owns the row, wherever the table
    // lives, so moving the table must not break the lookup.
    const auto check = [](const loglib::FormatSpec &format, std::string text) {
        LogTable table;
        const ParseOutcome outcome =
            ParseIntoTable(table, MemorySource(std::move(text)), format, ParserOptionsFor(table));
        REQUIRE(outcome.errors.empty());
        REQUIRE(table.RowCount() == 2);

        LogTable moved = std::move(table);
        LogTable movedAgain;
        movedAgain = std::move(moved);

        const LogLine &first = movedAgain.Data().Lines()[0];
        const LogLine &second = movedAgain.Data().Lines()[1];
        const KeyIndex &keys = movedAgain.Keys();
        CHECK(AsStringView(test_common::ValueByName(first, keys, "level")) == std::string_view{"info"});
        CHECK(AsStringView(test_common::ValueByName(second, keys, "level")) == std::string_view{"warn"});
        const std::vector<std::string> names = test_common::KeyNames(first, keys);
        CHECK(std::ranges::find(names, "level") != names.end());
    };

    SECTION("JSON")
    {
        check(JsonSpec(), "{\"level\":\"info\"}\n{\"level\":\"warn\"}\n");
    }
    SECTION("logfmt")
    {
        check(LogfmtSpec(), "level=info\nlevel=warn\n");
    }
    SECTION("CSV")
    {
        check(CsvSpec(), "level\ninfo\nwarn\n");
    }
    SECTION("regex")
    {
        check(RegexSpec({.pattern = R"(^(?<level>\w+)$)"}), "info\nwarn\n");
    }
}

namespace
{

[[nodiscard]] std::string LevelRows(const std::vector<std::string> &levels, int count)
{
    std::string bytes;
    for (int i = 0; i < count; ++i)
    {
        bytes +=
            R"({"level":")" + levels[static_cast<size_t>(i) % levels.size()] + R"(","n":)" + std::to_string(i) + "}\n";
    }
    return bytes;
}

// Checks that the level cells are enumeration ids and that both the table and the rows turn them into the right text.
void CheckLevelCells(const LogTable &table, const std::vector<std::string> &levels, size_t rows)
{
    REQUIRE(table.RowCount() == rows);
    const KeyId levelKey = table.Keys().Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    size_t levelColumn = table.ColumnCount();
    for (size_t column = 0; column < table.ColumnCount(); ++column)
    {
        if (table.GetHeader(column) == "level")
        {
            levelColumn = column;
        }
    }
    REQUIRE(levelColumn < table.ColumnCount());
    REQUIRE(table.Data().Lines()[0].IsDictRef(levelKey));
    for (size_t row = 0; row < rows; ++row)
    {
        const std::string &expected = levels[row % levels.size()];
        CHECK(AsStringView(table.GetValue(row, levelColumn)) == std::string_view{expected});
        CHECK(AsStringView(table.Data().Lines()[row].GetValue(levelKey)) == std::string_view{expected});
    }
}

} // namespace

TEST_CASE("Enumeration cells resolve after the table is moved", "[table_loader][enum]")
{
    // The rows find their dictionaries through their source, so the dictionaries must stay where the sources point
    // when the table moves.
    const std::vector<std::string> levels = {"info", "warn", "error"};
    constexpr int ROWS = 300;
    const std::string bytes = LevelRows(levels, ROWS);

    LogTable table;
    SECTION("file source")
    {
        const TestLogFile file("table_loader_enum_move.jsonl");
        ParseIntoTable(table, FileSourceOf(file, bytes), JsonSpec(), ParserOptionsFor(table));
    }
    SECTION("stream source")
    {
        ParseStreamInto(table, JsonSpec(), bytes);
    }
    table.ApplyPlacements(table.FinishTypeDetection().placements);
    CheckLevelCells(table, levels, ROWS);

    LogTable moved(std::move(table));
    CheckLevelCells(moved, levels, ROWS);

    LogTable assigned;
    assigned = std::move(moved);
    CheckLevelCells(assigned, levels, ROWS);
}

TEST_CASE("Enumeration cells resolve after Reset and loading another file", "[table_loader][enum]")
{
    const std::vector<std::string> firstLevels = {"info", "warn"};
    const std::vector<std::string> secondLevels = {"debug", "trace", "fatal"};
    constexpr int ROWS = 200;

    LogTable table;
    const TestLogFile first("table_loader_enum_reset_a.jsonl");
    ParseIntoTable(table, FileSourceOf(first, LevelRows(firstLevels, ROWS)), JsonSpec(), ParserOptionsFor(table));
    table.ApplyPlacements(table.FinishTypeDetection().placements);
    CheckLevelCells(table, firstLevels, ROWS);

    table.Reset();
    const TestLogFile second("table_loader_enum_reset_b.jsonl");
    ParseIntoTable(table, FileSourceOf(second, LevelRows(secondLevels, ROWS)), JsonSpec(), ParserOptionsFor(table));
    table.ApplyPlacements(table.FinishTypeDetection().placements);
    CheckLevelCells(table, secondLevels, ROWS);
}

TEST_CASE("A filter reads every stream source of a table while lines are appended", "[table_loader][read_scope]")
{
    // Two stream sources, as when a rotated series is followed. A writer keeps appending lines to both while the
    // filter reads rows of both, so the filter must hold the read lock of each source and not only of the last one.
    constexpr int ROWS_PER_SOURCE = 400;
    const auto rows = [](int first) {
        std::string bytes;
        for (int i = first; i < first + ROWS_PER_SOURCE; ++i)
        {
            bytes += R"({"msg":")" + std::string(i % 2 == 0 ? "keep-" : "drop-") + std::to_string(i) + "\"}\n";
        }
        return bytes;
    };

    LogTable table;
    InMemoryBytesProducer firstProducer(rows(0), 4096);
    auto first = std::make_unique<StreamLineSource>("first.log");
    StreamLineSource *firstPtr = first.get();
    ParseIntoTable(table, firstProducer, std::move(first), JsonSpec(), ParserOptionsFor(table));
    InMemoryBytesProducer secondProducer(rows(ROWS_PER_SOURCE), 4096);
    auto second = std::make_unique<StreamLineSource>("second.log");
    StreamLineSource *secondPtr = second.get();
    ParseIntoTable(table, secondProducer, std::move(second), JsonSpec(), ParserOptionsFor(table));
    table.ApplyPlacements(table.FinishTypeDetection().placements);
    REQUIRE(table.RowCount() == 2 * ROWS_PER_SOURCE);
    REQUIRE(table.Data().Sources().size() == 2);

    const auto expression = ParseQuery("msg:keep", TimeZoneContext{});
    REQUIRE(expression.has_value());
    const CompiledFilterExpression compiled = CompileFilter(*expression, table);

    std::atomic<bool> stop{false};
    std::thread writer([&] {
        while (!stop.load(std::memory_order_acquire))
        {
            static_cast<void>(firstPtr->AppendLine(R"({"msg":"late"})", std::string{}));
            static_cast<void>(secondPtr->AppendLine(R"({"msg":"late"})", std::string{}));
        }
    });
    for (int round = 0; round < 50; ++round)
    {
        CHECK(FilterAcceptedRows(table, compiled).size() == ROWS_PER_SOURCE);
    }
    stop.store(true, std::memory_order_release);
    writer.join();
}

TEST_CASE("Detection read-ahead is parsed first and exactly once", "[table_loader][read_ahead]")
{
    // The caller already took the first lines, and the producer hands out the rest a few bytes at a time, so the
    // detection peek takes several reads. Every line must reach the table once, in order.
    constexpr int LINES = 60;
    std::string readAhead;
    std::string rest;
    for (int i = 0; i < LINES; ++i)
    {
        (i < 3 ? readAhead : rest) += "level=info n=" + std::to_string(i) + "\n";
    }
    InMemoryBytesProducer producer(rest, 3);
    LogTable table;
    auto source = std::make_unique<StreamLineSource>("memory.log");
    StreamLineSource &sourceRef = *source;
    table.AddSource(std::move(source));
    TableSink sink(table);
    const FormatSpec detected = DetectAndParseStream(
        producer,
        sourceRef,
        sink,
        ParserOptionsFor(table),
        StreamDetection{.peekTimeout = std::chrono::milliseconds{0}},
        readAhead
    );
    CHECK(detected.format == LogFormat::Logfmt);

    REQUIRE(table.RowCount() == LINES);
    for (int i = 0; i < LINES; ++i)
    {
        const LogLine &line = table.Data().Lines()[static_cast<size_t>(i)];
        CHECK(line.Source()->RawLine(line.LineId()) == "level=info n=" + std::to_string(i));
    }
}
