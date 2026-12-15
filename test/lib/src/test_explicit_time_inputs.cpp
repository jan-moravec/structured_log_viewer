#include "common.hpp"
#include "parse_only.hpp"
#include "table_from_data.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib/time/internal/timestamp_parsing.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/log_line_debug.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib::internal;

namespace
{

constexpr std::int64_t HOUR_US = 3'600'000'000;

/** @brief Microseconds since the epoch of a wall-clock time read as UTC. */
std::int64_t Micros(int year, unsigned month, unsigned day, int hour, int minute, int second)
{
    const auto days =
        std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}};
    const auto total = std::chrono::duration_cast<std::chrono::microseconds>(days.time_since_epoch()) +
                       std::chrono::hours{hour} + std::chrono::minutes{minute} + std::chrono::seconds{second};
    return total.count();
}

struct CollectingSink : ParseSink
{
    KeyIndex keys;
    std::vector<RowBatch> batches;
    bool finished = false;

    KeyIndex &Keys() override
    {
        return keys;
    }
    void OnStarted() override
    {
    }
    void OnBatch(RowBatch batch) override
    {
        batches.push_back(std::move(batch));
    }
    void OnFinished(bool /*cancelled*/) override
    {
        finished = true;
    }

    [[nodiscard]] std::vector<const LogLine *> Lines() const
    {
        std::vector<const LogLine *> lines;
        for (const RowBatch &batch : batches)
        {
            for (const LogLine &line : batch.lines)
            {
                lines.push_back(&line);
            }
        }
        return lines;
    }

    [[nodiscard]] std::vector<loglib::ParseError> Errors() const
    {
        std::vector<loglib::ParseError> errors;
        for (const RowBatch &batch : batches)
        {
            errors.insert(errors.end(), batch.errors.begin(), batch.errors.end());
        }
        return errors;
    }
};

Column TimeColumn(std::string key, std::string parseFormat)
{
    Column column;
    column.header = key;
    column.keys = {std::move(key)};
    column.type = ColumnType::Time;
    column.printFormat = "%F %H:%M:%S";
    column.parseFormats = {std::move(parseFormat)};
    return column;
}

/** @brief Parses a JSON Lines file and returns the TimeStamp in the first row's "ts" field, in microseconds. */
std::int64_t ParsedTimestampMicros(const std::string &content, const ParserOptions &options)
{
    const TestLogFile file("explicit_time_input.json");
    file.Write(content);
    auto source = std::make_unique<FileLineSource>(file.GetFilePath());
    FileLineSource *sourcePtr = source.get();
    internal::BufferingSink sink(std::move(source));
    ParseFile(*sourcePtr, JsonSpec(), sink, options);
    const LogData data = sink.TakeData();
    REQUIRE(data.Lines().size() >= 1);
    const LogValue value = test_common::ValueByName(data.Lines()[0], data.Keys(), "ts");
    const auto *stamp = std::get_if<TimeStamp>(&value);
    REQUIRE(stamp != nullptr);
    return stamp->time_since_epoch().count();
}

} // namespace

TEST_CASE("Two tables in one process format the same timestamp in their own display zones", "[explicit_time_inputs]")
{
    const TimeZoneContext berlin = TimeZoneContext::Load(FindTestTzdata(), "Europe/Berlin");
    const TimeZoneContext newYork = TimeZoneContext::Load(FindTestTzdata(), "America/New_York");

    // The files stay alive as long as the tables that map them.
    std::vector<std::unique_ptr<TestLogFile>> files;
    const auto makeTable = [&files] {
        files.push_back(
            std::make_unique<TestLogFile>("explicit_time_display_" + std::to_string(files.size()) + ".json")
        );
        const TestLogFile &file = *files.back();
        file.Write("{}\n");
        auto source = file.CreateFileLineSource();
        FileLineSource *sourcePtr = source.get();
        KeyIndex keys;
        std::vector<LogLine> lines;
        lines.push_back(
            test_common::MakeLine(
                test_common::LogMap{{"ts", TimeStamp{std::chrono::microseconds{Micros(2026, 1, 15, 12, 0, 0)}}}},
                keys,
                *sourcePtr,
                0
            )
        );
        LogData data(std::move(source), std::move(lines), std::move(keys));
        ColumnLayout manager;
        LogConfiguration configuration;
        configuration.columns.push_back(TimeColumn("ts", "%F %T"));
        manager.SetColumns(std::move(configuration).columns);
        return test_common_lib::TableFromData(std::move(data), std::move(manager));
    };

    const LogTable utcTable = makeTable();
    LogTable berlinTable = makeTable();
    LogTable newYorkTable = makeTable();
    berlinTable.SetTimeSettings({.displayZone = berlin});
    newYorkTable.SetTimeSettings({.displayZone = newYork});

    CHECK(utcTable.FormattedValueAt(0, 0) == "2026-01-15 12:00:00.000");
    CHECK(berlinTable.FormattedValueAt(0, 0) == "2026-01-15 13:00:00.000");
    CHECK(newYorkTable.FormattedValueAt(0, 0) == "2026-01-15 07:00:00.000");

    SECTION("A move keeps both zones")
    {
        berlinTable.SetTimeSettings({.displayZone = berlin, .sourceTime = {.zone = newYork}});
        LogTable moved(std::move(berlinTable));
        CHECK(moved.TimeSettings().displayZone.IanaName() == "Europe/Berlin");
        CHECK(moved.TimeSettings().sourceTime.zone.IanaName() == "America/New_York");
        CHECK(moved.FormattedValueAt(0, 0) == "2026-01-15 13:00:00.000");

        LogTable assigned;
        assigned = std::move(moved);
        CHECK(assigned.TimeSettings().displayZone.IanaName() == "Europe/Berlin");
        CHECK(assigned.TimeSettings().sourceTime.zone.IanaName() == "America/New_York");
    }

    SECTION("Reset keeps both zones")
    {
        LogTable table = makeTable();
        table.SetTimeSettings({.displayZone = berlin, .sourceTime = {.zone = newYork}});
        table.Reset();
        CHECK(table.TimeSettings().displayZone.IanaName() == "Europe/Berlin");
        CHECK(table.TimeSettings().sourceTime.zone.IanaName() == "America/New_York");
    }

    SECTION("A new table is UTC until a zone is set")
    {
        const LogTable fresh{};
        CHECK(fresh.TimeSettings().displayZone.IanaName() == TimeZoneContext{}.IanaName());
        CHECK(fresh.TimeSettings().sourceTime.zone.IanaName() == TimeZoneContext{}.IanaName());
    }
}

TEST_CASE("A parse reads timestamps without an offset in the zone it is given", "[explicit_time_inputs]")
{
    // 2026-03-29 02:30 does not exist in Europe/Berlin: the clocks jump from 02:00 to 03:00.
    const std::string content = R"({"ts":"2026-03-29 02:30:00"})"
                                "\n";
    const std::int64_t wallClock = Micros(2026, 3, 29, 2, 30, 0);
    const TimeZoneContext berlin = TimeZoneContext::Load(FindTestTzdata(), "Europe/Berlin");

    ParserOptions berlinOptions;
    berlinOptions.columns = {TimeColumn("ts", "%F %T")};
    berlinOptions.sourceTime.zone = berlin;

    ParserOptions defaultOptions;
    defaultOptions.columns = {TimeColumn("ts", "%F %T")};

    // The documented result of the zone's own conversion.
    CHECK(ParsedTimestampMicros(content, berlinOptions) == berlin.LocalToUtc(wallClock));
    CHECK(berlin.LocalToUtc(wallClock) != wallClock);

    // A default ParserOptions reads the text as UTC.
    CHECK(ParsedTimestampMicros(content, defaultOptions) == wallClock);
}

TEST_CASE("A file parse reads the clock once, however many lines and batches it has", "[explicit_time_inputs]")
{
    std::string content;
    for (int i = 0; i < 2000; ++i)
    {
        content += "{\"ts\":\"Jan 10 10:00:00\"}\n";
    }
    const TestLogFile file("explicit_time_clock_reads.json");
    file.Write(content);
    auto source = std::make_unique<FileLineSource>(file.GetFilePath());
    FileLineSource *sourcePtr = source.get();
    internal::BufferingSink sink(std::move(source));

    std::atomic<int> reads = 0;
    ParserOptions options;
    options.columns = {TimeColumn("ts", "%b %e %H:%M:%S")};
    options.batchSizeBytes = 4 * 1024;
    options.sourceTime.clock = [&reads] {
        ++reads;
        return std::chrono::system_clock::time_point{std::chrono::sys_days{std::chrono::year{2026} / 1 / 15}};
    };
    ParseFile(*sourcePtr, JsonSpec(), sink, options);
    CHECK(sink.TakeData().Lines().size() == 2000);
    CHECK(reads == 1);
}

TEST_CASE("A reference time fixes the year of a syslog timestamp for the whole parse", "[explicit_time_inputs]")
{
    const std::string content = "{\"ts\":\"Dec 31 23:59:59\"}\n"
                                "{\"ts\":\"Jan  1 00:00:00\"}\n";

    const auto parseYears = [&content](std::chrono::system_clock::time_point reference) {
        const TestLogFile file("explicit_time_reference.json");
        file.Write(content);
        auto source = std::make_unique<FileLineSource>(file.GetFilePath());
        FileLineSource *sourcePtr = source.get();
        internal::BufferingSink sink(std::move(source));
        ParserOptions options;
        options.columns = {TimeColumn("ts", "%b %e %H:%M:%S")};
        options.sourceTime.clock = FixedClock(reference);
        ParseFile(*sourcePtr, JsonSpec(), sink, options);
        const LogData data = sink.TakeData();
        std::vector<std::int64_t> micros;
        for (const LogLine &line : data.Lines())
        {
            const LogValue value = test_common::ValueByName(line, data.Keys(), "ts");
            const auto *stamp = std::get_if<TimeStamp>(&value);
            REQUIRE(stamp != nullptr);
            micros.push_back(stamp->time_since_epoch().count());
        }
        return micros;
    };

    const auto at = [](int year, unsigned month, unsigned day) {
        return std::chrono::system_clock::time_point{
            std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}}
        };
    };

    // In mid-January, December belongs to the year before and January to this year.
    const auto january = parseYears(at(2026, 1, 15));
    REQUIRE(january.size() == 2);
    CHECK(january[0] == Micros(2025, 12, 31, 23, 59, 59));
    CHECK(january[1] == Micros(2026, 1, 1, 0, 0, 0));

    // The same lines in the same parse use the same reference, so a later clock does not change them.
    const auto december = parseYears(at(2026, 12, 31));
    REQUIRE(december.size() == 2);
    CHECK(december[0] == Micros(2026, 12, 31, 23, 59, 59));
    CHECK(december[1] == Micros(2026, 1, 1, 0, 0, 0));
}

TEST_CASE("Feb 29 in a syslog timestamp parses with a leap-year reference only", "[explicit_time_inputs]")
{
    TimeStamp out{};
    const auto at = [](int year, unsigned month, unsigned day) {
        return std::chrono::system_clock::time_point{
            std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}}
        };
    };
    CHECK(TryParseSyslogRfc3164Timestamp("Feb 29 12:00:00", out, at(2024, 6, 1)));
    CHECK(out.time_since_epoch().count() == Micros(2024, 2, 29, 12, 0, 0));
    CHECK_FALSE(TryParseSyslogRfc3164Timestamp("Feb 29 12:00:00", out, at(2025, 6, 1)));
}

TEST_CASE("A stream parse reads the read-ahead bytes before the producer's bytes", "[explicit_time_inputs]")
{
    InMemoryBytesProducer producer("{\"n\":3}\n");
    StreamLineSource source(std::filesystem::path("unread.log"));
    const std::string readAhead = "{\"n\":1}\n{\"n\":2}\n";

    SECTION("A parse processes them before the producer's bytes")
    {
        CollectingSink sink;
        ParseStream(producer, source, JsonSpec(), sink, ParserOptions{}, readAhead);
        REQUIRE(sink.finished);
        REQUIRE(sink.Errors().empty());

        const auto lines = sink.Lines();
        REQUIRE(lines.size() == 3);
        for (std::size_t i = 0; i < lines.size(); ++i)
        {
            const LogValue value = test_common::ValueByName(*lines[i], sink.Keys(), "n");
            const auto *number = std::get_if<std::int64_t>(&value);
            REQUIRE(number != nullptr);
            CHECK(*number == static_cast<std::int64_t>(i + 1));
        }
    }

    SECTION("DetectAndParseStream keeps the read-ahead it was given")
    {
        CollectingSink sink;
        static_cast<void>(DetectAndParseStream(
            producer,
            source,
            sink,
            ParserOptions{},
            StreamDetection{.peekTimeout = std::chrono::milliseconds{0}},
            readAhead
        ));
        REQUIRE(sink.finished);

        const auto lines = sink.Lines();
        REQUIRE(lines.size() == 3);
        const LogValue first = test_common::ValueByName(*lines[0], sink.Keys(), "n");
        const LogValue last = test_common::ValueByName(*lines[2], sink.Keys(), "n");
        REQUIRE(std::get_if<std::int64_t>(&first) != nullptr);
        REQUIRE(std::get_if<std::int64_t>(&last) != nullptr);
        CHECK(*std::get_if<std::int64_t>(&first) == 1);
        CHECK(*std::get_if<std::int64_t>(&last) == 3);
    }
}

TEST_CASE("The logfmt continuation switch belongs to the parser", "[explicit_time_inputs]")
{
    const std::string payload = "level=info msg=\"first record\"\n"
                                "\ttab-indented continuation\n";

    const auto rowCount = [&payload](const loglib::FormatSpec &format) {
        InMemoryBytesProducer producer(payload);
        StreamLineSource source(std::filesystem::path("logfmt.log"));
        CollectingSink sink;
        ParseStream(producer, source, format, sink, ParserOptions{});
        REQUIRE(sink.finished);
        return sink.Lines().size();
    };

    CHECK(rowCount(LogfmtSpec()) == 1);
    CHECK(rowCount(LogfmtSpec(true)) == 1);
    CHECK(rowCount(LogfmtSpec(false)) == 2);
    CHECK(rowCount(FormatSpec{.format = loglib::LogFormat::Logfmt, .continuation = ContinuationMode::Indented}) == 1);
    CHECK(rowCount(FormatSpec{.format = loglib::LogFormat::Logfmt}) == 2);

    // The detection callback may change the detected format, and the parse uses what it leaves.
    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("logfmt.log"));
    CollectingSink sink;
    const FormatSpec detected = DetectAndParseStream(
        producer,
        source,
        sink,
        ParserOptions{},
        StreamDetection{
            .peekTimeout = std::chrono::milliseconds{0},
            .onDetected = [](FormatSpec &spec) {
                CHECK(spec.continuation == ContinuationMode::Indented);
                spec.continuation = ContinuationMode::None;
            },
        }
    );
    CHECK(detected.format == loglib::LogFormat::Logfmt);
    CHECK(detected.continuation == ContinuationMode::None);
    CHECK(sink.Lines().size() == 2);
}

TEST_CASE("A saved regex source restores its multi-line parse without the template", "[explicit_time_inputs]")
{
    // The pattern is deliberately not in any template registry.
    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const std::string payload = "error boom\n"
                                "\tat Foo.bar\n"
                                "\tat Baz.qux\n"
                                "info recovered\n";

    SourceDescriptor saved;
    saved.kind = SourceDescriptor::Kind::NetworkStream;
    saved.format.format = loglib::LogFormat::Regex;
    saved.locators = {{.path = "tcp://example", .key = "tcp://example"}};
    saved.format.regex.pattern = pattern;
    saved.format.continuation = ContinuationMode::Indented;

    LogConfiguration configuration;
    configuration.source = saved;
    const TestLogFile configFile("explicit_time_source.json");
    SaveConfiguration(configuration, configFile.GetFilePath(), SaveScope::Full);

    const LogConfiguration loaded = LoadConfiguration(configFile.GetFilePath());
    REQUIRE(loaded.source.has_value());
    const SourceDescriptor &restored = *loaded.source;
    CHECK(restored.format.continuation == ContinuationMode::Indented);
    CHECK(restored.format.regex.headerAnchor.empty());
    CHECK(RegexTemplateCatalog::Builtin().FindByPattern(restored.format.regex.pattern) == nullptr);

    const loglib::FormatSpec format = RegexSpec(restored.format.regex, restored.format.continuation);
    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("regex.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});
    REQUIRE(sink.finished);
    CHECK(sink.Errors().empty());
    CHECK(sink.Lines().size() == 2);
}

TEST_CASE("Detection of a multi-line template reports its continuation settings", "[explicit_time_inputs]")
{
    const std::string sample = "2024-04-28 04:02:03,123 ERROR [main] boom\n"
                               "Traceback (most recent call last):\n"
                               "  File \"a.py\", line 7\n"
                               "2024-04-28 04:02:04,001 INFO [main] recovered\n"
                               "2024-04-28 04:02:05,001 INFO [main] again\n";
    const auto detected = DetectFormat(sample);
    if (!detected.has_value() || detected->format != loglib::LogFormat::Regex)
    {
        SKIP("No shipped template matches this sample.");
    }
    const RegexTemplate *tmpl = RegexTemplateCatalog::Builtin().FindByPattern(detected->regex.pattern);
    REQUIRE(tmpl != nullptr);
    CHECK(detected->continuation == tmpl->continuation);
    CHECK(detected->regex.headerAnchor == tmpl->regex.headerAnchor);
}

TEST_CASE("A print format that no value accepts is replaced on load and never throws", "[explicit_time_inputs]")
{
    ColumnLayout manager;
    manager.SetColumns(
        loglib::ParseConfiguration(R"({"version":1,"columns":[
        {"header":"latency","keys":["latency"],"printFormat":"{:q}","type":"any","parseFormats":[],"visible":true},
        {"header":"ok","keys":["ok"],"printFormat":"{:.1f}","type":"any","parseFormats":[],"visible":true}
    ]})")
            .columns
    );

    const auto &columns = manager.Columns();
    REQUIRE(columns.size() == 2);
    CHECK(columns[0].printFormat == "{}");
    CHECK(columns[1].printFormat == "{:.1f}");

    const std::vector<std::string> warnings = manager.TakeWarnings();
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].contains("latency"));
    CHECK(warnings[0].contains("{:q}"));
    CHECK(manager.TakeWarnings().empty());

    SECTION("A format set on a column later is checked too")
    {
        manager.SetColumnPrintFormat(1, "{:q}");
        CHECK(manager.Columns()[1].printFormat == "{}");
        CHECK(manager.TakeWarnings().size() == 1);
    }

    SECTION("A format that only some value types accept falls back to plain text for the others")
    {
        manager.SetColumnPrintFormat(1, "{:d}");
        REQUIRE(manager.TakeWarnings().empty());
        const TestLogFile file("explicit_time_print.json");
        file.Write("{}\n");
        auto source = file.CreateFileLineSource();
        FileLineSource *sourcePtr = source.get();
        KeyIndex keys;
        std::vector<LogLine> lines;
        lines.push_back(test_common::MakeLine(test_common::LogMap{{"ok", 1.5}}, keys, *sourcePtr, 0));
        LogData data(std::move(source), std::move(lines), std::move(keys));
        loglib::LogTable table = test_common_lib::TableFromData(std::move(data), std::move(manager));
        REQUIRE(table.Layout().Columns()[1].printFormat == "{:d}");
        // The "ok" column is the second one, but the table finds cells by key, so ask for its index.
        CHECK_NOTHROW(table.FormattedValueAt(0, 1));
        CHECK(table.FormattedValueAt(0, 1) == "1.5");
    }
}

TEST_CASE("Time print formats are kept as written", "[explicit_time_inputs]")
{
    const char *const json = R"({"version":1,"columns":[
        {"header":"when","keys":["when"],"printFormat":"{:q}","type":"time","parseFormats":[],"visible":true},
        {"header":"blank","keys":["blank"],"printFormat":"","type":"time","parseFormats":[],"visible":true}
    ]})";

    ColumnLayout manager(loglib::ParseConfiguration(json).columns);

    REQUIRE(manager.Columns().size() == 2);
    CHECK(manager.Columns()[0].printFormat == "{:q}");
    CHECK(manager.Columns()[1].printFormat == "%F %H:%M:%S");
    CHECK(manager.TakeWarnings().empty());
}

namespace
{

constexpr std::size_t CLOCK_TEST_LINES_PER_BATCH = 300;

std::chrono::system_clock::time_point UtcTime(int year, unsigned month, unsigned day, int hour, int minute, int second)
{
    return std::chrono::system_clock::time_point{
        std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}} +
        std::chrono::hours{hour} + std::chrono::minutes{minute} + std::chrono::seconds{second}
    };
}

/**
 * @brief A stream of two batches of syslog timestamps. The clock moves from 31 December to 1 January between them.
 *
 * The key is not a name that marks a time, so the parser converts it only when a column asks for it, and with the
 * clock the test gives it rather than the real one.
 */
struct NewYearStream
{
    std::string firstBatch;
    std::string secondBatch;
    std::chrono::system_clock::time_point now = UtcTime(2025, 12, 31, 23, 59, 59);

    NewYearStream()
    {
        for (std::size_t i = 0; i < CLOCK_TEST_LINES_PER_BATCH; ++i)
        {
            firstBatch += "{\"logged\":\"Dec 31 23:59:58\"}\n";
            secondBatch += "{\"logged\":\"Jan  1 00:00:01\"}\n";
        }
    }

    /** @brief Each read returns one batch worth of lines, so the loop flushes between them. */
    [[nodiscard]] std::unique_ptr<InMemoryBytesProducer> MakeProducer() const
    {
        return std::make_unique<InMemoryBytesProducer>(firstBatch + secondBatch, firstBatch.size());
    }

    /** @brief Moves the clock past midnight once the first batch has reached the sink. */
    void PassMidnight()
    {
        now = UtcTime(2026, 1, 1, 0, 0, 2);
    }
};

/** @brief Forwards every batch to a table, and moves the stream's clock after the first one. */
struct TableFeedingSink final : ParseSink
{
    TableFeedingSink(LogTable &tableToFeed, NewYearStream &streamToMove)
        : table(&tableToFeed), stream(&streamToMove)
    {
    }

    KeyIndex &Keys() override
    {
        return table->Keys();
    }
    void OnStarted() override
    {
    }
    void OnBatch(RowBatch batch) override
    {
        (void)table->AppendBatch(std::move(batch));
        ++batches;
        stream->PassMidnight();
    }
    void OnFinished(bool /*cancelled*/) override
    {
    }

    LogTable *table;
    NewYearStream *stream;
    int batches = 0;
};

std::int64_t TimestampMicros(const LogData &data, std::size_t row)
{
    const LogValue value = test_common::ValueByName(data.Lines()[row], data.Keys(), "logged");
    const auto *stamp = std::get_if<TimeStamp>(&value);
    REQUIRE(stamp != nullptr);
    return stamp->time_since_epoch().count();
}

} // namespace

TEST_CASE(
    "A stream reads the clock for each batch when the parser converts a syslog timestamp", "[explicit_time_inputs]"
)
{
    NewYearStream stream;
    const auto producer = stream.MakeProducer();
    auto source = std::make_unique<StreamLineSource>(std::filesystem::path("new_year.log"));

    struct MovingSink : CollectingSink
    {
        explicit MovingSink(NewYearStream &streamToMove)
            : stream(&streamToMove)
        {
        }
        void OnBatch(RowBatch batch) override
        {
            CollectingSink::OnBatch(std::move(batch));
            stream->PassMidnight();
        }
        NewYearStream *stream;
    } sink(stream);

    ParserOptions options;
    options.columns = {TimeColumn("logged", "%b %e %H:%M:%S")};
    options.sourceTime.clock = [&stream] { return stream.now; };
    ParseStream(*producer, *source, JsonSpec(), sink, options);

    REQUIRE(sink.batches.size() >= 2);
    const auto lines = sink.Lines();
    REQUIRE(lines.size() == 2 * CLOCK_TEST_LINES_PER_BATCH);
    const auto micros = [&](std::size_t row) {
        const LogValue value = test_common::ValueByName(*lines[row], sink.Keys(), "logged");
        const auto *stamp = std::get_if<TimeStamp>(&value);
        REQUIRE(stamp != nullptr);
        return stamp->time_since_epoch().count();
    };
    CHECK(micros(0) == Micros(2025, 12, 31, 23, 59, 58));
    CHECK(micros(CLOCK_TEST_LINES_PER_BATCH) == Micros(2026, 1, 1, 0, 0, 1));
}

TEST_CASE(
    "A stream reads the clock for each batch when the table converts a syslog timestamp", "[explicit_time_inputs]"
)
{
    NewYearStream stream;
    const auto producer = stream.MakeProducer();
    auto source = std::make_unique<StreamLineSource>(std::filesystem::path("new_year.log"));

    LogConfiguration configuration;
    configuration.columns.push_back({
        .header = "logged",
        .keys = {"logged"},
        .printFormat = "%F %H:%M:%S",
        .type = ColumnType::Time,
        .parseFormats = {"%b %e %H:%M:%S"},
    });
    LogTable table(ColumnLayout(configuration.columns));
    table.SetTimeSettings({.sourceTime = {.clock = [&stream] { return stream.now; }}});
    StreamLineSource *sourcePtr = source.get();
    table.AddSource(std::move(source));

    TableFeedingSink sink(table, stream);
    ParseStream(*producer, *sourcePtr, JsonSpec(), sink, ParserOptions{});

    REQUIRE(sink.batches >= 2);
    REQUIRE(table.RowCount() == 2 * CLOCK_TEST_LINES_PER_BATCH);
    CHECK(TimestampMicros(table.Data(), 0) == Micros(2025, 12, 31, 23, 59, 58));
    CHECK(TimestampMicros(table.Data(), CLOCK_TEST_LINES_PER_BATCH) == Micros(2026, 1, 1, 0, 0, 1));
}

TEST_CASE("A table reads the clock per batch for a stream and once for a file", "[explicit_time_inputs]")
{
    int reads = 0;
    const auto clock = [&reads] {
        ++reads;
        return UtcTime(2026, 6, 1, 0, 0, 0);
    };

    LogTable stream;
    stream.SetTimeSettings({.sourceTime = {.clock = clock}});
    reads = 0;
    stream.AddSource(std::make_unique<StreamLineSource>(std::filesystem::path("clock.log")));
    (void)stream.AppendBatch(RowBatch{});
    (void)stream.AppendBatch(RowBatch{});
    CHECK(reads == 3);

    const TestLogFile file("explicit_time_clock.json");
    file.Write("{}\n");
    LogTable fixed;
    fixed.SetTimeSettings({.sourceTime = {.clock = clock}});
    reads = 0;
    fixed.AddSource(file.CreateFileLineSource());
    (void)fixed.AppendBatch(RowBatch{});
    (void)fixed.AppendBatch(RowBatch{});
    CHECK(reads == 1);
    CHECK(fixed.CurrentReferenceTime() == UtcTime(2026, 6, 1, 0, 0, 0));

    // A stream added after the file, such as its tail, makes the table read the clock per batch from then on.
    reads = 0;
    fixed.AddSource(std::make_unique<StreamLineSource>(std::filesystem::path("clock_tail.log")));
    (void)fixed.AppendBatch(RowBatch{});
    (void)fixed.AppendBatch(RowBatch{});
    CHECK(reads == 2);
}
