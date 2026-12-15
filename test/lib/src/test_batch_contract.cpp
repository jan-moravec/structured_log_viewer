#include "common.hpp"
#include "parse_only.hpp"
#include "table_fixture.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/parse/internal/line_decoder.hpp>
#include <loglib/parse/internal/static_parser_pipeline.hpp>
#include <loglib/parse/internal/streaming_parse_loop.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib/time/internal/timestamp_parsing.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib::internal;

namespace
{

/** Keeps every batch of a parse, in order, with the number of OnStarted and OnFinished calls. */
class RecordingSink final : public ParseSink
{
public:
    KeyIndex &Keys() override
    {
        return mKeys;
    }

    void OnStarted() override
    {
        ++started;
    }

    void OnBatch(RowBatch batch) override
    {
        // A file source learns its line offsets from the batches, as it does when a table consumes them. Without
        // them its rows cannot give their raw text.
        if (fileSource != nullptr)
        {
            fileSource->AppendLineOffsets(batch.localLineOffsets);
            for (const MultiLineRecordSpan &span : batch.multiLineSpans)
            {
                fileSource->RegisterMultiLineRecord(span.headerLineId, span.lastLineId);
            }
        }
        batches.push_back(std::move(batch));
    }

    void OnFinished(bool cancelled) override
    {
        ++finished;
        wasCancelled = cancelled;
    }

    [[nodiscard]] std::size_t LastLineNumber() const
    {
        return batches.empty() ? 0 : batches.back().lastLineNumber;
    }

    [[nodiscard]] std::vector<ParseError> Errors() const
    {
        std::vector<ParseError> errors;
        for (const RowBatch &batch : batches)
        {
            errors.insert(errors.end(), batch.errors.begin(), batch.errors.end());
        }
        return errors;
    }

    [[nodiscard]] std::size_t RowCount() const
    {
        std::size_t rows = 0;
        for (const RowBatch &batch : batches)
        {
            rows += batch.lines.size();
        }
        return rows;
    }

    // The rows point into the source, so it lives as long as the sink and is declared first. The batches are destroyed
    // before it.
    std::unique_ptr<FileLineSource> fileSource;
    std::unique_ptr<BytesProducer> streamProducer;
    std::unique_ptr<StreamLineSource> streamSource;
    std::vector<RowBatch> batches;
    int started = 0;
    int finished = 0;
    bool wasCancelled = false;

private:
    KeyIndex mKeys;
};

/** Parses bytes in a format as a file, with a given batch size, and keeps the sink for inspection. */
void ParseAsFile(
    const loglib::FormatSpec &format,
    const std::string &fileName,
    const std::string &bytes,
    std::size_t batchSizeBytes,
    RecordingSink &sink,
    unsigned int threads = 0
)
{
    sink.fileSource = MemorySource(bytes, fileName);
    ParserOptions options;
    options.batchSizeBytes = batchSizeBytes;
    options.threads = threads;
    ParseFile(*sink.fileSource, format, sink, options);
}

/** Parses bytes in a format as a stream, delivered in chunks, and keeps the sink for inspection. */
void ParseAsStream(
    const loglib::FormatSpec &format,
    const std::string &bytes,
    std::size_t chunkSize,
    RecordingSink &sink,
    const ParserOptions &options = {}
)
{
    sink.streamProducer = std::make_unique<InMemoryBytesProducer>(bytes, chunkSize);
    sink.streamSource = std::make_unique<StreamLineSource>("memory.log");
    ParseStream(*sink.streamProducer, *sink.streamSource, format, sink, options);
}

} // namespace

TEST_CASE("The last batch of a parse holds the number of lines read", "[batch_contract][line_count]")
{
    const loglib::FormatSpec json = JsonSpec();
    const loglib::FormatSpec logfmt = LogfmtSpec();

    struct Case
    {
        const char *name;
        const loglib::FormatSpec *format;
        std::string bytes;
        std::size_t lines;
        std::size_t rows;
    };
    const std::vector<Case> cases = {
        {
            .name = "three JSON lines",
            .format = &json,
            .bytes = "{\"a\":1}\n{\"a\":2}\n{\"a\":3}\n",
            .lines = 3,
            .rows = 3,
        },
        {
            .name = "logfmt records over five physical lines",
            .format = &logfmt,
            .bytes = "level=info msg=first\n  continued line\nlevel=info msg=second\n  more\nlevel=info msg=third\n",
            .lines = 5,
            .rows = 3,
        },
        {.name = "no final newline", .format = &json, .bytes = "{\"a\":1}\n{\"a\":2}", .lines = 2, .rows = 2},
        {.name = "trailing blank lines", .format = &json, .bytes = "{\"a\":1}\n\n\n", .lines = 3, .rows = 1},
        {.name = "a bad line", .format = &json, .bytes = "{\"a\":1}\nnot json\n{\"a\":3}\n", .lines = 3, .rows = 2},
        {.name = "empty input", .format = &json, .bytes = "", .lines = 0, .rows = 0},
    };

    for (const Case &c : cases)
    {
        SECTION(c.name)
        {
            RecordingSink fileSink;
            ParseAsFile(*c.format, "batch_contract_lines.log", c.bytes, 0, fileSink);
            CHECK(fileSink.finished == 1);
            CHECK(fileSink.LastLineNumber() == c.lines);
            CHECK(fileSink.RowCount() == c.rows);

            for (const std::size_t chunk : {std::size_t{1}, std::size_t{7}, std::string::npos})
            {
                RecordingSink streamSink;
                ParseAsStream(*c.format, c.bytes, chunk, streamSink);
                INFO("chunk size " << chunk);
                CHECK(streamSink.finished == 1);
                CHECK(streamSink.LastLineNumber() == c.lines);
                CHECK(streamSink.RowCount() == c.rows);
            }
        }
    }
}

TEST_CASE(
    "A stream row reads its string values from the raw line, and keeps the ones that are not in it",
    "[batch_contract][stream_slices]"
)
{
    const loglib::FormatSpec json = JsonSpec();
    const std::string bytes = "{\"msg\":\"plain text\",\"note\":\"two\\nlines\",\"n\":5}\n";
    RecordingSink sink;
    ParseAsStream(json, bytes, std::string::npos, sink);
    REQUIRE(sink.RowCount() == 1);
    const LogLine &line = sink.batches.front().lines.front();
    const KeyId msg = sink.Keys().Find("msg");
    const KeyId note = sink.Keys().Find("note");

    const CompactLogValue *msgSlot = line.FindCompact(msg);
    REQUIRE(msgSlot != nullptr);
    CHECK(msgSlot->tag == CompactTag::Slice);
    CHECK(*line.PeekStringView(msg) == "plain text");
    CHECK(std::get<std::string>(line.Value(msg)) == "plain text");

    // The escaped value is not a substring of the raw line, so it stays an owned string.
    const CompactLogValue *noteSlot = line.FindCompact(note);
    REQUIRE(noteSlot != nullptr);
    CHECK(noteSlot->tag == CompactTag::OwnedString);
    CHECK(*line.PeekStringView(note) == "two\nlines");

    // Evicting the line ends both kinds of view.
    sink.streamSource->EvictBefore(line.LineId() + 1);
    CHECK(!line.PeekStringView(msg).has_value());
}

TEST_CASE("A stream counts an oversized line that it drops", "[batch_contract][line_count]")
{
    const std::string bytes = "{\"a\":1}\n" + std::string(200, 'x') + "\n{\"a\":3}\n";
    ParserOptions options;
    options.maxLineBytes = 64;
    RecordingSink sink;
    ParseAsStream(JsonSpec(), bytes, 16, sink, options);

    CHECK(sink.LastLineNumber() == 3);
    CHECK(sink.RowCount() == 2);
    const auto errors = sink.Errors();
    REQUIRE(errors.size() == 1);
    CHECK(errors[0].firstLine == 2);
    CHECK(errors[0].lastLine == 2);
}

TEST_CASE("The line number of every batch never goes backwards", "[batch_contract][line_count]")
{
    std::string bytes;
    for (int i = 0; i < 5000; ++i)
    {
        bytes += "{\"a\":" + std::to_string(i) + "}\n";
    }
    RecordingSink fileSink;
    ParseAsFile(JsonSpec(), "batch_contract_monotonic.jsonl", bytes, 4096, fileSink);
    RecordingSink streamSink;
    ParseAsStream(JsonSpec(), bytes, 1000, streamSink);

    for (const RecordingSink *sink : {&fileSink, &streamSink})
    {
        std::size_t previous = 0;
        for (const RowBatch &batch : sink->batches)
        {
            CHECK(batch.lastLineNumber >= previous);
            previous = batch.lastLineNumber;
        }
        CHECK(sink->LastLineNumber() == 5000);
    }
}

namespace
{

/** Appends every batch to a table, like the CLI does, and remembers whether a batch made the table convert a column. */
class AppendingSink final : public ParseSink
{
public:
    explicit AppendingSink(LogTable &table)
        : mTable(&table)
    {
    }

    KeyIndex &Keys() override
    {
        return mTable->Keys();
    }

    void OnStarted() override
    {
    }

    void OnBatch(RowBatch batch) override
    {
        const auto result = mTable->AppendBatch(std::move(batch));
        if (RewrittenColumns(result).has_value())
        {
            tableConvertedColumns = true;
        }
    }

    void OnFinished(bool /*cancelled*/) override
    {
    }

    bool tableConvertedColumns = false;

private:
    LogTable *mTable;
};

[[nodiscard]] LogConfiguration TimeConfiguration(const std::string &key = "ts")
{
    LogConfiguration configuration;
    Column ts;
    ts.header = key;
    ts.keys = {key};
    ts.type = ColumnType::Time;
    ts.printFormat = "%F %T";
    ts.parseFormats = {"%F %T"};
    configuration.columns.push_back(ts);
    return configuration;
}

constexpr const char *TIME_LINES = "{\"ts\":\"2026-01-15 12:00:00\"}\n{\"ts\":\"2026-01-15 12:00:01\"}\n";

/**
 * Parses two lines with a time value into a table and checks the time cells. The key is ts, a name that marks a time,
 * or when, which does not. Returns whether the table had to convert a column.
 */
[[nodiscard]] bool ParseTimeLinesIntoTable(bool passTimeColumns, const std::string &key)
{
    std::string bytes = TIME_LINES;
    if (key != "ts")
    {
        bytes.replace(bytes.find("ts"), 2, key);
        bytes.replace(bytes.find("ts"), 2, key);
    }
    auto source = MemorySource(bytes, "batch_contract_time.jsonl");
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.SetLayout(loglib::ColumnLayout(TimeConfiguration(key).columns));
    table.AddSource(std::move(source));

    ParserOptions options;
    if (passTimeColumns)
    {
        options.columns = table.Layout().Columns();
    }
    AppendingSink sink(table);
    ParseFile(*sourcePtr, JsonSpec(), sink, options);

    REQUIRE(table.RowCount() == 2);
    REQUIRE(table.ColumnCount() >= 1);
    CHECK(table.ColumnHeader(0) == key);
    for (std::size_t row = 0; row < 2; ++row)
    {
        CHECK(std::holds_alternative<TimeStamp>(table.ValueAt(row, 0)));
    }
    return sink.tableConvertedColumns;
}

} // namespace

TEST_CASE("Every batch lists the time keys the parser converted", "[batch_contract][time_keys]")
{
    ParserOptions options;
    options.columns = TimeConfiguration().columns;
    Column second;
    second.header = "when";
    second.keys = {"when", "ts"};
    second.type = ColumnType::Time;
    second.parseFormats = {"%F %T"};
    options.columns.push_back(second);

    const std::string bytes = TIME_LINES;
    SECTION("a file")
    {
        RecordingSink sink;
        auto source = MemorySource(bytes, "batch_contract_time_keys.jsonl");
        ParseFile(*source, JsonSpec(), sink, options);
        REQUIRE_FALSE(sink.batches.empty());
        const KeyId ts = sink.Keys().Find("ts");
        const KeyId when = sink.Keys().Find("when");
        REQUIRE(ts != INVALID_KEY_ID);
        REQUIRE(when != INVALID_KEY_ID);
        std::vector<KeyId> expected = {ts, when};
        std::ranges::sort(expected);
        for (const RowBatch &batch : sink.batches)
        {
            CHECK(batch.convertedTimeKeys == expected);
        }
    }
    SECTION("a stream")
    {
        RecordingSink sink;
        ParseAsStream(JsonSpec(), bytes, 5, sink, options);
        REQUIRE_FALSE(sink.batches.empty());
        std::vector<KeyId> expected = {sink.Keys().Find("ts"), sink.Keys().Find("when")};
        std::ranges::sort(expected);
        for (const RowBatch &batch : sink.batches)
        {
            CHECK(batch.convertedTimeKeys == expected);
        }
    }
    SECTION("an empty input still carries the list")
    {
        RecordingSink sink;
        ParseAsStream(JsonSpec(), "", 5, sink, options);
        REQUIRE(sink.batches.size() == 1);
        CHECK(sink.batches[0].convertedTimeKeys.size() == 2);
    }
    SECTION("no columns give the keys that are named like times, from the first batch")
    {
        RecordingSink sink;
        ParseAsStream(JsonSpec(), bytes, 5, sink);
        REQUIRE_FALSE(sink.batches.empty());
        const std::vector<KeyId> expected = {sink.Keys().Find("ts")};
        for (const RowBatch &batch : sink.batches)
        {
            CHECK(batch.convertedTimeKeys == expected);
        }
    }
    SECTION("a key that a configured column of another type uses is not converted")
    {
        ParserOptions textOptions;
        textOptions.columns.push_back(Column{.header = "ts", .keys = {"ts"}, .type = ColumnType::String});
        RecordingSink sink;
        ParseAsStream(JsonSpec(), bytes, 5, sink, textOptions);
        for (const RowBatch &batch : sink.batches)
        {
            CHECK(batch.convertedTimeKeys.empty());
        }
    }
}

TEST_CASE(
    "A parse without columns still gives time cells for a Time column whose key is not named like a time",
    "[batch_contract][time_keys]"
)
{
    CHECK(ParseTimeLinesIntoTable(false, "when"));
}

TEST_CASE(
    "A parse with time columns gives the same cells without a table-side back-fill", "[batch_contract][time_keys]"
)
{
    CHECK_FALSE(ParseTimeLinesIntoTable(true, "when"));
}

TEST_CASE(
    "A parse without columns converts a key named like a time, so the table has nothing to convert",
    "[batch_contract][time_keys]"
)
{
    CHECK_FALSE(ParseTimeLinesIntoTable(false, "ts"));
}

namespace
{

/** Writes a value with its type, so that Int64 5 and Double 5 differ. */
[[nodiscard]] std::string DescribeValue(const LogValue &value)
{
    struct Visitor
    {
        std::string operator()(std::string_view v) const
        {
            return "s:" + std::string(v);
        }
        std::string operator()(const std::string &v) const
        {
            return "s:" + v;
        }
        std::string operator()(int64_t v) const
        {
            return "i:" + std::to_string(v);
        }
        std::string operator()(uint64_t v) const
        {
            return "u:" + std::to_string(v);
        }
        std::string operator()(double v) const
        {
            return "d:" + std::to_string(v);
        }
        std::string operator()(bool v) const
        {
            return v ? "b:true" : "b:false";
        }
        std::string operator()(TimeStamp v) const
        {
            return "t:" + std::to_string(v.time_since_epoch().count());
        }
        std::string operator()(std::monostate /*unused*/) const
        {
            return "null";
        }
    };
    return std::visit(Visitor{}, value);
}

/** One text per row: every key of the parse in key text order, with the value and its type. */
[[nodiscard]] std::vector<std::string> DescribeRows(RecordingSink &sink)
{
    const KeyIndex &keys = sink.Keys();
    std::vector<std::pair<std::string, KeyId>> ordered;
    for (const std::string &key : SortedKeys(keys))
    {
        ordered.emplace_back(key, keys.Find(key));
    }
    std::vector<std::string> rows;
    for (const RowBatch &batch : sink.batches)
    {
        for (const LogLine &line : batch.lines)
        {
            std::string text;
            for (const auto &[key, id] : ordered)
            {
                const LogValue value = line.Value(id);
                if (!std::holds_alternative<std::monostate>(value))
                {
                    text += key + "=" + DescribeValue(value) + ";";
                }
            }
            rows.push_back(std::move(text));
        }
    }
    return rows;
}

[[nodiscard]] std::vector<std::string> NewKeysOf(const RecordingSink &sink)
{
    std::vector<std::string> keys;
    for (const RowBatch &batch : sink.batches)
    {
        keys.insert(keys.end(), batch.newKeys.begin(), batch.newKeys.end());
    }
    return keys;
}

/** The facts of a parse that must not depend on how the bytes arrived. */
struct Observed
{
    std::size_t lastLine = 0;
    std::vector<std::string> errors;
    std::vector<std::string> rows;
    std::vector<std::string> rawLines;
    std::vector<std::string> newKeys;
};

void CheckSame(const Observed &actual, const Observed &expected)
{
    CHECK(actual.lastLine == expected.lastLine);
    CHECK(actual.errors == expected.errors);
    CHECK(actual.rows == expected.rows);
    CHECK(actual.rawLines == expected.rawLines);
    CHECK(actual.newKeys == expected.newKeys);
}

/** The raw text of every row, read back through the row's own source. */
[[nodiscard]] std::vector<std::string> RawLinesOf(const RecordingSink &sink)
{
    std::vector<std::string> raw;
    for (const RowBatch &batch : sink.batches)
    {
        for (const LogLine &line : batch.lines)
        {
            raw.push_back(line.Source()->RawLine(line.LineId()));
        }
    }
    return raw;
}

[[nodiscard]] Observed Observe(RecordingSink &sink)
{
    std::vector<std::string> errors;
    for (const ParseError &error : sink.Errors())
    {
        errors.push_back(std::to_string(error.firstLine) + "-" + std::to_string(error.lastLine) + ": " + error.message);
    }
    return Observed{
        .lastLine = sink.LastLineNumber(),
        .errors = std::move(errors),
        .rows = DescribeRows(sink),
        .rawLines = RawLinesOf(sink),
        .newKeys = NewKeysOf(sink),
    };
}

/** Parses the bytes as a file for each batch size and as a stream for each chunk size, and compares them all. */
void CheckStaticAndStreamAgree(const loglib::FormatSpec &format, const std::string &bytes, const std::string &fileName)
{
    RecordingSink reference;
    ParseAsFile(format, fileName, bytes, 4096, reference);
    const Observed expected = Observe(reference);
    CHECK(reference.finished == 1);
    CHECK(expected.rows.size() > 10);

    for (const std::size_t batchSize : {std::size_t{64}, std::size_t{257}})
    {
        RecordingSink sink;
        ParseAsFile(format, fileName, bytes, batchSize, sink);
        INFO("file, batch size " << batchSize);
        CheckSame(Observe(sink), expected);
    }
    for (const std::size_t chunk : {std::size_t{1}, std::size_t{64}, std::size_t{257}, std::size_t{4096}})
    {
        RecordingSink sink;
        ParseAsStream(format, bytes, chunk, sink);
        INFO("stream, chunk size " << chunk);
        CheckSame(Observe(sink), expected);
    }
}

[[nodiscard]] std::string JsonInput()
{
    std::string bytes;
    for (int i = 0; i < 60; ++i)
    {
        bytes += R"({"id":)" + std::to_string(i) + R"(,"msg":"line )" + std::to_string(i) + "\"";
        if (i % 7 == 0)
        {
            bytes += ",\"extra" + std::to_string(i) + "\":true";
        }
        if (i % 11 == 0)
        {
            bytes += R"(,"esc\u0041":1.5)";
        }
        bytes += "}\n";
        if (i == 20)
        {
            bytes += "not json at all\n\n";
        }
    }
    return bytes;
}

[[nodiscard]] std::string LogfmtInput()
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

[[nodiscard]] std::string CsvInput()
{
    std::string bytes = "\nid,name,empty\n";
    for (int i = 0; i < 40; ++i)
    {
        bytes += std::to_string(i) + ",name" + std::to_string(i) + ",\n";
        if (i == 10)
        {
            bytes += "1,2,3,4,5\n";
        }
        if (i == 20)
        {
            bytes += "9,\"unterminated\n";
        }
    }
    return bytes;
}

[[nodiscard]] std::string RegexInput()
{
    std::string bytes;
    for (int i = 0; i < 30; ++i)
    {
        bytes += std::to_string(1000 + i) + " INFO message " + std::to_string(i) + "\n";
        if (i % 5 == 0)
        {
            bytes += "    at frame one\n    at frame two\n";
        }
    }
    return bytes;
}

} // namespace

TEST_CASE("The same bytes as a file and as a stream give the same batches", "[batch_contract][equivalence]")
{
    SECTION("json")
    {
        CheckStaticAndStreamAgree(JsonSpec(), JsonInput(), "batch_contract_eq.jsonl");
    }
    SECTION("logfmt with continuations")
    {
        CheckStaticAndStreamAgree(LogfmtSpec(), LogfmtInput(), "batch_contract_eq.log");
    }
    SECTION("csv")
    {
        CheckStaticAndStreamAgree(CsvSpec(), CsvInput(), "batch_contract_eq.csv");
    }
    SECTION("multi-line regex")
    {
        const loglib::FormatSpec format = RegexSpec(
            {
                .pattern = R"(^(?<ts>\d+) (?<level>[A-Z]+) (?<msg>.*)$)",
            },
            ContinuationMode::UntilNextHeader
        );
        CheckStaticAndStreamAgree(format, RegexInput(), "batch_contract_eq_regex.log");
    }
}

TEST_CASE(
    "A malformed CSV header gives a file and a stream the same errors and no rows", "[batch_contract][equivalence][csv]"
)
{
    const std::string bytes = "\n\"name,value\n1,2\n3,4\n";

    RecordingSink reference;
    ParseAsFile(CsvSpec(), "batch_contract_bad_header.csv", bytes, 4096, reference);
    const Observed expected = Observe(reference);
    CHECK(expected.rows.empty());
    CHECK(expected.errors.size() == 1);
    CHECK(expected.newKeys.empty());

    for (const std::size_t chunk : {std::size_t{1}, std::size_t{4}, std::size_t{4096}})
    {
        RecordingSink sink;
        ParseAsStream(CsvSpec(), bytes, chunk, sink);
        INFO("stream, chunk size " << chunk);
        // The file parse stops at the header, so only the last line number differs from the stream.
        const Observed actual = Observe(sink);
        CHECK(actual.errors == expected.errors);
        CHECK(actual.rows == expected.rows);
        CHECK(actual.newKeys == expected.newKeys);
    }
}

TEST_CASE(
    "Continuation lines at the start of the input are reported the same way as a file and as a stream",
    "[batch_contract][equivalence][orphan]"
)
{
    const std::string oneLine = "    orphan one\n";
    const std::string twoLines = "    orphan one\n    orphan two\n";
    for (const std::string &lead : {oneLine, twoLines})
    {
        CAPTURE(lead);
        SECTION("logfmt")
        {
            CheckStaticAndStreamAgree(LogfmtSpec(), lead + LogfmtInput(), "batch_contract_orphan.log");
        }
        SECTION("indented regex")
        {
            const loglib::FormatSpec format =
                RegexSpec({.pattern = R"(^(?<ts>\d+) (?<level>[A-Z]+) (?<msg>.*)$)"}, ContinuationMode::Indented);
            CheckStaticAndStreamAgree(format, lead + RegexInput(), "batch_contract_orphan_indented.log");
        }
        SECTION("multi-line regex")
        {
            const loglib::FormatSpec format = RegexSpec(
                {
                    .pattern = R"(^(?<ts>\d+) (?<level>[A-Z]+) (?<msg>.*)$)",
                },
                ContinuationMode::UntilNextHeader
            );
            CheckStaticAndStreamAgree(format, lead + RegexInput(), "batch_contract_orphan_regex.log");
        }
    }
}

TEST_CASE(
    "A numeric message keeps the continuation lines that follow it", "[batch_contract][equivalence][numeric_capture]"
)
{
    const std::string bytes = "1000 404\n    trace a\n    trace b\n1001 500\n1002 200\n    trace c\n";
    for (const ContinuationMode mode : {ContinuationMode::Indented, ContinuationMode::UntilNextHeader})
    {
        const loglib::FormatSpec format = RegexSpec({.pattern = R"(^(?<ts>\d+) (?<msg>\d+)$)"}, mode);
        for (const bool asFile : {true, false})
        {
            CAPTURE(mode, asFile);
            RecordingSink sink;
            if (asFile)
            {
                ParseAsFile(format, "batch_contract_numeric.log", bytes, 4096, sink);
            }
            else
            {
                ParseAsStream(format, bytes, 4096, sink);
            }
            CHECK(sink.Errors().empty());
            const std::vector<std::string> rows = DescribeRows(sink);
            REQUIRE(rows.size() == 3);
            CHECK(rows[0].contains("msg=s:404\n    trace a\n    trace b;"));
            CHECK(rows[1].contains("msg=s:500;"));
            CHECK(rows[2].contains("msg=s:200\n    trace c;"));
        }
    }
}

TEST_CASE(
    "Every built-in regex template gives the same batches as a file and as a stream",
    "[batch_contract][equivalence][templates]"
)
{
    const RegexTemplateCatalog &catalog = RegexTemplateCatalog::Builtin();
    for (std::size_t i = 0; i < catalog.Builtins().size(); ++i)
    {
        const RegexTemplate &tmpl = catalog.Builtins()[i];
        const std::string &slug = catalog.BuiltinSlugs()[i];
        REQUIRE_FALSE(tmpl.sampleLines.empty());
        // The samples are repeated so that the parse spans several batches at the smallest batch size.
        std::string bytes;
        for (int repeat = 0; repeat < 12; ++repeat)
        {
            for (const std::string &sample : tmpl.sampleLines)
            {
                bytes += sample + "\n";
            }
        }
        const loglib::FormatSpec format = RegexSpec(tmpl.regex, tmpl.continuation);

        INFO("template " << slug);
        RecordingSink reference;
        ParseAsFile(format, slug + ".log", bytes, 4096, reference);
        const Observed expected = Observe(reference);
        CHECK(reference.finished == 1);
        CHECK(expected.errors.empty());
        CHECK(expected.rows.size() >= tmpl.sampleLines.size() * 12);

        for (const std::size_t batchSize : {std::size_t{64}, std::size_t{257}})
        {
            RecordingSink sink;
            ParseAsFile(format, slug + ".log", bytes, batchSize, sink);
            INFO("file, batch size " << batchSize);
            CheckSame(Observe(sink), expected);
        }
        for (const std::size_t chunk : {std::size_t{1}, std::size_t{257}, std::size_t{4096}})
        {
            RecordingSink sink;
            ParseAsStream(format, bytes, chunk, sink);
            INFO("stream, chunk size " << chunk);
            CheckSame(Observe(sink), expected);
        }
    }
}

namespace
{

/** What a table shows for a parse: the headers, the column types, and every cell as a type, text and enum id. */
struct TableText
{
    std::vector<std::string> headers;
    std::vector<ColumnType> columnTypes;
    std::vector<std::string> cells;
};

[[nodiscard]] TableText DescribeTable(const LogTable &table)
{
    TableText text;
    const auto &columns = table.Layout().Columns();
    for (std::size_t column = 0; column < table.ColumnCount(); ++column)
    {
        text.headers.push_back(table.ColumnHeader(column));
        text.columnTypes.push_back(column < columns.size() ? columns[column].type : ColumnType::Any);
    }
    for (std::size_t row = 0; row < table.RowCount(); ++row)
    {
        for (std::size_t column = 0; column < table.ColumnCount(); ++column)
        {
            const auto enumId = table.EnumValueIdAt(row, column);
            const auto level = table.LevelAt(row, column);
            // A string is a view into the file or an owned string, depending on the source. Both are text.
            const std::size_t rawType = table.ValueAt(row, column).index();
            const std::size_t valueType = rawType <= 1 ? 0 : rawType;
            text.cells.push_back(
                std::to_string(valueType) + "|" + table.FormattedValueAt(row, column) +
                "|enum:" + (enumId.has_value() ? std::to_string(static_cast<unsigned>(*enumId)) : std::string("-")) +
                "|level:" + (level.has_value() ? std::to_string(static_cast<int>(*level)) : std::string("-"))
            );
        }
    }
    return text;
}

[[nodiscard]] TableText TableFromFile(
    const loglib::FormatSpec &format, const std::string &bytes, const std::string &fileName, std::size_t batchSizeBytes
)
{
    auto source = MemorySource(bytes, fileName);
    FileLineSource *sourcePtr = source.get();
    LogTable table;
    table.AddSource(std::move(source));
    AppendingSink sink(table);
    ParserOptions options;
    options.batchSizeBytes = batchSizeBytes;
    ParseFile(*sourcePtr, format, sink, options);
    static_cast<void>(table.FinishTypeDetection());
    return DescribeTable(table);
}

[[nodiscard]] TableText TableFromStream(
    const loglib::FormatSpec &format, const std::string &bytes, std::size_t chunkSize
)
{
    auto producer = std::make_unique<InMemoryBytesProducer>(bytes, chunkSize);
    auto source = std::make_unique<StreamLineSource>("memory.log");
    StreamLineSource *sourcePtr = source.get();
    LogTable table;
    table.AddSource(std::move(source));
    AppendingSink sink(table);
    ParseStream(*producer, *sourcePtr, format, sink, ParserOptions{});
    static_cast<void>(table.FinishTypeDetection());
    return DescribeTable(table);
}

} // namespace

TEST_CASE(
    "Enumeration and level columns come out the same from a file and from a stream",
    "[batch_contract][equivalence][table]"
)
{
    std::string bytes;
    constexpr std::array<const char *, 5> LEVELS{"INFO", "WARN", "ERROR", "DEBUG", "info"};
    constexpr std::array<const char *, 3> SERVICES{"auth", "billing", "search"};
    for (int i = 0; i < 150; ++i)
    {
        bytes += R"({"level":")" + std::string(LEVELS.at(static_cast<std::size_t>(i) % LEVELS.size())) +
                 R"(","svc":")" + SERVICES.at(static_cast<std::size_t>(i) % SERVICES.size()) + R"(","id":)" +
                 std::to_string(i) + R"(,"msg":"unique message )" + std::to_string(i) + "\"}\n";
    }

    const TableText expected = TableFromFile(JsonSpec(), bytes, "batch_contract_table.jsonl", 4096);
    REQUIRE(expected.headers.size() == 4);
    REQUIRE(expected.cells.size() == 150 * 4);
    // The test is only worth something if the table did classify the columns.
    CHECK(std::ranges::find(expected.columnTypes, ColumnType::Level) != expected.columnTypes.end());
    CHECK(std::ranges::find(expected.columnTypes, ColumnType::Enumeration) != expected.columnTypes.end());

    const auto checkSame = [&](const TableText &actual) {
        CHECK(actual.headers == expected.headers);
        CHECK(actual.columnTypes == expected.columnTypes);
        CHECK(actual.cells == expected.cells);
    };
    for (const std::size_t batchSize : {std::size_t{64}, std::size_t{257}})
    {
        INFO("file, batch size " << batchSize);
        checkSame(TableFromFile(JsonSpec(), bytes, "batch_contract_table.jsonl", batchSize));
    }
    for (const std::size_t chunk : {std::size_t{1}, std::size_t{257}, std::size_t{4096}})
    {
        INFO("stream, chunk size " << chunk);
        checkSame(TableFromStream(JsonSpec(), bytes, chunk));
    }
}

TEST_CASE("Declared keys are announced before the keys of rows", "[batch_contract][declared_keys]")
{
    SECTION("a CSV column that is empty in every row still appears")
    {
        const std::string bytes = "a,b,c\n1,2,\n3,4,\n";
        RecordingSink fileSink;
        ParseAsFile(CsvSpec(), "batch_contract_declared.csv", bytes, 0, fileSink);
        RecordingSink streamSink;
        ParseAsStream(CsvSpec(), bytes, 3, streamSink);
        const std::vector<std::string> expected = {"a", "b", "c"};
        CHECK(NewKeysOf(fileSink) == expected);
        CHECK(NewKeysOf(streamSink) == expected);
    }
    SECTION("a regex group that never matches still appears")
    {
        const loglib::FormatSpec format = RegexSpec({.pattern = R"(^(?<a>\d+)(?: (?<b>x))?$)"});
        const std::string bytes = "1\n2\n";
        RecordingSink fileSink;
        ParseAsFile(format, "batch_contract_declared.log", bytes, 0, fileSink);
        RecordingSink streamSink;
        ParseAsStream(format, bytes, 3, streamSink);
        for (const RecordingSink *sink : {&fileSink, &streamSink})
        {
            const auto keys = NewKeysOf(*sink);
            CHECK(std::ranges::find(keys, "a") != keys.end());
            CHECK(std::ranges::find(keys, "b") != keys.end());
            CHECK(sink->RowCount() == 2);
        }
    }
    SECTION("a key that only appears in rows is announced once, in input order")
    {
        const std::string bytes = "{\"z\":1}\n{\"a\":1}\n{\"z\":2,\"m\":1}\n{\"a\":3,\"b\":1}\n";
        for (const std::size_t batchSize : {std::size_t{8}, std::size_t{0}})
        {
            RecordingSink sink;
            ParseAsFile(JsonSpec(), "batch_contract_order.jsonl", bytes, batchSize, sink, 4);
            const std::vector<std::string> expected = {"z", "a", "m", "b"};
            CHECK(NewKeysOf(sink) == expected);
        }
    }
}

TEST_CASE("A JSON number's type follows the value's own text", "[batch_contract][json_numbers]")
{
    const std::string bytes =
        "{\"n\":5.5}\n{\"n\":5}\n{\"n\":7.0}\n{\"n\":-3}\n{\"n\":18446744073709551615}\n{\"n\":5}\n{\"n\":6}\n"
        "{\"n\":1e2}\n{\"n\":5}\n{\"n\":18446744073709551615}\n{\"n\":1000000000000000000}\n";
    const std::vector<std::string> expected = {
        "n=d:5.500000;",
        "n=i:5;",
        "n=d:7.000000;",
        "n=i:-3;",
        "n=u:18446744073709551615;",
        "n=i:5;",
        "n=i:6;",
        "n=d:100.000000;",
        "n=i:5;",
        "n=u:18446744073709551615;",
        "n=i:1000000000000000000;",
    };

    SECTION("a file, one thread and several")
    {
        for (const unsigned int threads : {1U, 4U})
        {
            for (const std::size_t batchSize : {std::size_t{8}, std::size_t{0}})
            {
                RecordingSink sink;
                ParseAsFile(JsonSpec(), "batch_contract_numbers.jsonl", bytes, batchSize, sink, threads);
                INFO("threads " << threads << ", batch size " << batchSize);
                CHECK(DescribeRows(sink) == expected);
            }
        }
    }
    SECTION("a stream")
    {
        RecordingSink sink;
        ParseAsStream(JsonSpec(), bytes, 5, sink);
        CHECK(DescribeRows(sink) == expected);
    }
}

namespace
{

/** Collects what an export writes. */
class StringExportSink final : public ExportSink
{
public:
    void Write(std::string_view bytes) override
    {
        text.append(bytes);
    }
    void Finish() override
    {
    }

    std::string text;
};

/**
 * Sixteen keys, each first seen in its own block of rows, so the order of the columns depends on which worker meets a
 * key first. The numeric key mixes 5 and 5.5 across and inside blocks, so its cell types depend on the cache of the
 * worker that parses a row. A block ends with a block of rows that hold every key.
 */
[[nodiscard]] std::string DeterminismInput()
{
    constexpr int KEY_COUNT = 16;
    constexpr int ROWS_PER_BLOCK = 400;
    std::string bytes;
    for (int block = 0; block <= KEY_COUNT; ++block)
    {
        const int keysInBlock = std::min(block + 1, KEY_COUNT);
        for (int row = 0; row < ROWS_PER_BLOCK; ++row)
        {
            bytes += "{\"id\":" + std::to_string((block * ROWS_PER_BLOCK) + row);
            bytes += (row % 3 == block % 2) ? ",\"num\":5" : ",\"num\":5.5";
            // Several keys start in the same block, in an order that differs from the order of their key text.
            for (int k = 0; k < keysInBlock; ++k)
            {
                const int key = (KEY_COUNT - 1) - k;
                bytes +=
                    ",\"key_" + std::to_string(key) + "\":\"value of the key in block " + std::to_string(block) + "\"";
            }
            bytes += "}\n";
        }
    }
    return bytes;
}

/** What a parse leaves in a table: the column order, the type of every cell, and the JSON Lines export. */
struct TableFacts
{
    std::vector<std::string> headers;
    std::vector<std::vector<std::size_t>> cellTypes;
    std::string jsonLines;
};

[[nodiscard]] TableFacts ParseIntoTable(
    const loglib::FormatSpec &format,
    const std::string &fileName,
    unsigned int threads,
    const std::string &bytes,
    std::size_t batchSizeBytes
)
{
    auto source = MemorySource(bytes, fileName);
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    ParserOptions options;
    options.threads = threads;
    options.batchSizeBytes = batchSizeBytes;
    AppendingSink sink(table);
    ParseFile(*sourcePtr, format, sink, options);

    TableFacts facts;
    const std::size_t columns = table.ColumnCount();
    for (std::size_t column = 0; column < columns; ++column)
    {
        facts.headers.push_back(table.ColumnHeader(column));
        std::vector<std::size_t> types;
        types.reserve(table.RowCount());
        for (std::size_t row = 0; row < table.RowCount(); ++row)
        {
            types.push_back(table.ValueAt(row, column).index());
        }
        facts.cellTypes.push_back(std::move(types));
    }

    std::vector<std::size_t> rows(table.RowCount());
    std::iota(rows.begin(), rows.end(), std::size_t{0});
    std::vector<std::size_t> allColumns(columns);
    std::iota(allColumns.begin(), allColumns.end(), std::size_t{0});
    ExportRequest rowSource{
        .table = &table,
        .rows = rows,
        .columns = allColumns,
        .includeAllFieldsForJson = true,
        .includeHeaderRow = false,
    };
    StringExportSink exportSink;
    rowSource.format = ExportFormat::JsonLines;
    loglib::ExportRows(rowSource, exportSink);
    facts.jsonLines = std::move(exportSink.text);
    return facts;
}

} // namespace

namespace
{

constexpr int DETERMINISM_ROWS = 6800;

/** The same rows as DeterminismInput, written as logfmt. The keys of a block start in the same odd order. */
[[nodiscard]] std::string DeterminismLogfmtInput()
{
    constexpr int KEY_COUNT = 16;
    std::string bytes;
    for (int row = 0; row < DETERMINISM_ROWS; ++row)
    {
        const int block = row / 400;
        const int keysInBlock = std::min(block + 1, KEY_COUNT);
        bytes += "id=" + std::to_string(row);
        bytes += (row % 3 == block % 2) ? " num=5" : " num=5.5";
        for (int k = 0; k < keysInBlock; ++k)
        {
            bytes +=
                " key_" + std::to_string((KEY_COUNT - 1) - k) + "=\"value in block " + std::to_string(block) + "\"";
        }
        bytes += '\n';
        if (row % 97 == 0)
        {
            bytes += "  continuation of row " + std::to_string(row) + "\n";
        }
    }
    return bytes;
}

/** CSV with a fixed header, a number column that mixes 5 and 5.5, and empty cells in a column that fills up later. */
[[nodiscard]] std::string DeterminismCsvInput()
{
    std::string bytes = "id,num,msg,late\n";
    for (int row = 0; row < DETERMINISM_ROWS; ++row)
    {
        const int block = row / 400;
        bytes += std::to_string(row);
        bytes += (row % 3 == block % 2) ? ",5" : ",5.5";
        bytes += ",\"message, number " + std::to_string(row) + "\"";
        bytes += (block > 8) ? ",late value\n" : ",\n";
    }
    return bytes;
}

/** Records of a regex format with continuation lines, and a number group that mixes 5 and 5.5. */
[[nodiscard]] std::string DeterminismRegexInput()
{
    std::string bytes;
    for (int row = 0; row < DETERMINISM_ROWS; ++row)
    {
        const int block = row / 400;
        bytes += std::to_string(row);
        bytes += (row % 3 == block % 2) ? " 5 " : " 5.5 ";
        bytes += (block % 2 == 0) ? "INFO" : "WARN";
        bytes += " message " + std::to_string(row) + "\n";
        if (row % 53 == 0)
        {
            bytes += "    at frame " + std::to_string(row) + "\n";
        }
    }
    return bytes;
}

/** Parses with every thread count and batch size, five times each, and compares each result with a single thread. */
void CheckDeterministic(const loglib::FormatSpec &format, const std::string &bytes, const std::string &fileName)
{
    const TableFacts expected = ParseIntoTable(format, fileName, 1, bytes, 1024 * 1024);
    REQUIRE(expected.headers.size() >= 4);
    REQUIRE_FALSE(expected.jsonLines.empty());

    for (const unsigned int threads : {1U, 2U, 8U})
    {
        for (const std::size_t batchSize : {std::size_t{64} * 1024, std::size_t{1024} * 1024})
        {
            for (int run = 0; run < 5; ++run)
            {
                const TableFacts actual = ParseIntoTable(format, fileName, threads, bytes, batchSize);
                INFO("threads " << threads << ", batch size " << batchSize << ", run " << run);
                CHECK(actual.headers == expected.headers);
                CHECK(actual.cellTypes == expected.cellTypes);
                CHECK(actual.jsonLines == expected.jsonLines);
            }
        }
    }
}

} // namespace

TEST_CASE(
    "The same file gives the same columns, cell types and export for every thread count and batch size",
    "[batch_contract][determinism]"
)
{
    SECTION("json")
    {
        const std::string bytes = DeterminismInput();
        const TableFacts expected =
            ParseIntoTable(JsonSpec(), "batch_contract_determinism.jsonl", 1, bytes, 1024 * 1024);
        REQUIRE(expected.headers.size() == 18);
        // The first row of the first block decides the order of the keys it holds, and a later key follows in input
        // order.
        CHECK(expected.headers[0] == "id");
        CHECK(expected.headers[1] == "num");
        CHECK(expected.headers[2] == "key_15");
        CheckDeterministic(JsonSpec(), bytes, "batch_contract_determinism.jsonl");
    }
    SECTION("logfmt")
    {
        CheckDeterministic(LogfmtSpec(), DeterminismLogfmtInput(), "batch_contract_determinism.log");
    }
    SECTION("csv")
    {
        CheckDeterministic(CsvSpec(), DeterminismCsvInput(), "batch_contract_determinism.csv");
    }
    SECTION("regex")
    {
        const loglib::FormatSpec format = RegexSpec(
            {
                .pattern = R"(^(?<id>\d+) (?<num>\S+) (?<level>[A-Z]+) (?<msg>.*)$)",
            },
            ContinuationMode::UntilNextHeader
        );
        CheckDeterministic(format, DeterminismRegexInput(), "batch_contract_determinism_regex.log");
    }
}

namespace
{

/** Counts the calls a driver makes, and can throw from OnBatch or OnFinished. */
class CountingSink final : public ParseSink
{
public:
    enum class ThrowFrom
    {
        Nowhere,
        OnBatch,
        OnFinished,
    };

    explicit CountingSink(ThrowFrom throwFrom = ThrowFrom::Nowhere, int throwOnBatchCall = 2)
        : mThrowFrom(throwFrom), mThrowOnBatchCall(throwOnBatchCall)
    {
    }

    KeyIndex &Keys() override
    {
        return mKeys;
    }

    void OnStarted() override
    {
        ++started;
    }

    void OnBatch(RowBatch batch) override
    {
        ++batchCalls;
        if (finished > 0 || finishedCalls > 0)
        {
            callAfterFinish = true;
        }
        if (mThrowFrom == ThrowFrom::OnBatch && batchCalls == mThrowOnBatchCall)
        {
            throw BrokenPipe();
        }
        batches.push_back(std::move(batch));
    }

    void OnFinished(bool cancelled) override
    {
        ++finishedCalls;
        wasCancelled = cancelled;
        if (mThrowFrom == ThrowFrom::OnFinished)
        {
            throw BrokenPipe();
        }
        ++finished;
    }

    std::vector<RowBatch> batches;
    int started = 0;
    int batchCalls = 0;
    int finishedCalls = 0;
    int finished = 0;
    bool wasCancelled = false;
    bool callAfterFinish = false;

    [[nodiscard]] const RowBatch &LastBatch() const
    {
        REQUIRE_FALSE(batches.empty());
        return batches.back();
    }

private:
    ThrowFrom mThrowFrom;
    int mThrowOnBatchCall;
    KeyIndex mKeys;
};

/**
 * A decoder for the static driver. It throws on one line, turns "head" into a record whose "msg" field continues over
 * the indented lines that follow, and skips every other line, so it finds no rows in a file of other lines.
 */
template <class Exception> class ScriptedLineDecoder
{
public:
    ScriptedLineDecoder(std::string throwOnLine, Exception exception)
        : mThrowOnLine(std::move(throwOnLine)), mException(std::move(exception))
    {
    }

    internal::LineDecodeResult Decode(
        std::string_view line, internal::LineContext &ctx, std::vector<CompactLogValue> &out, std::string & /*errorOut*/
    )
    {
        out.clear();
        if (line == mThrowOnLine)
        {
            // The tests throw types that are not derived from std::exception on purpose.
            // NOLINTNEXTLINE(bugprone-std-exception-baseclass,bugprone-exception-copy-constructor-throws,cert-err60-cpp)
            throw mException;
        }
        if (line.starts_with(' '))
        {
            return internal::LineDecodeResult::Continue;
        }
        if (line == "head")
        {
            mTarget = ctx.keys.GetOrInsert("msg");
            const uint64_t offset = ctx.ownedBytes.size();
            ctx.ownedBytes.append(line);
            out.push_back(
                CompactLogValue::MakeOwnedString(offset, static_cast<uint32_t>(line.size())).WithKey(mTarget)
            );
            return internal::LineDecodeResult::Emit;
        }
        return internal::LineDecodeResult::Skip;
    }

    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return mTarget;
    }

private:
    std::string mThrowOnLine;
    Exception mException;
    KeyId mTarget = INVALID_KEY_ID;
};

/** Runs the static driver over about 300 short lines with a decoder that throws on one of them, in the third batch. */
template <class Exception> void RunStaticWithThrowingDecoder(CountingSink &sink, Exception exception)
{
    std::string bytes;
    for (int i = 0; i < 300; ++i)
    {
        bytes += "line " + std::to_string(i) + "\n";
    }
    auto source = MemorySource(bytes, "batch_contract_throwing_static.log");
    ParserOptions options;
    options.threads = 2;
    options.batchSizeBytes = 64;
    internal::RunStaticParserPipeline<ScriptedLineDecoder<Exception>>(*source, sink, options, [&] {
        return ScriptedLineDecoder<Exception>("line 30", exception);
    });
}

/** An exception type that is not derived from std::exception. */
struct NonStdException
{
    int code = 0;
};

/** A streaming decoder that throws on the line "boom" and otherwise emits an empty row. */
template <class Exception> class ThrowingLineDecoder
{
public:
    explicit ThrowingLineDecoder(Exception exception)
        : mException(std::move(exception))
    {
    }

    internal::LineDecodeResult Decode(
        std::string_view line,
        internal::LineContext & /*ctx*/,
        std::vector<CompactLogValue> &out,
        std::string & /*errorOut*/
    )
    {
        out.clear();
        if (line == "boom")
        {
            // NOLINTNEXTLINE(bugprone-std-exception-baseclass,bugprone-exception-copy-constructor-throws,cert-err60-cpp)
            throw mException;
        }
        return internal::LineDecodeResult::Emit;
    }

    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return INVALID_KEY_ID;
    }

private:
    Exception mException;
};

template <class Exception> void RunStreamWithThrowingDecoder(CountingSink &sink, Exception exception)
{
    InMemoryBytesProducer producer("one\ntwo\nthree\nboom\nfive\nsix\n", 4);
    StreamLineSource source("memory.log");
    ThrowingLineDecoder<Exception> decoder(std::move(exception));
    internal::RunStreamingParseLoop(producer, source, decoder, sink, ParserOptions{});
}

void CheckFinishedWithFailureError(const CountingSink &sink, const std::string &what)
{
    CHECK(sink.started == 1);
    CHECK(sink.finished == 1);
    CHECK(sink.finishedCalls == 1);
    CHECK_FALSE(sink.wasCancelled);
    CHECK_FALSE(sink.callAfterFinish);
    const auto &errors = sink.LastBatch().errors;
    REQUIRE(errors.size() >= 1);
    CHECK(errors.back().firstLine == 0);
    CHECK(errors.back().lastLine == 0);
    CHECK(errors.back().message == "Streaming parse failed: " + what);
}

} // namespace

TEST_CASE("A decoder that throws still finishes the sink, once, and the exception goes on", "[batch_contract][failure]")
{
    SECTION("the static driver")
    {
        CountingSink sink;
        CHECK_THROWS_WITH(RunStaticWithThrowingDecoder(sink, std::runtime_error("decoder failed")), "decoder failed");
        CheckFinishedWithFailureError(sink, "decoder failed");
    }
    SECTION("the streaming driver")
    {
        CountingSink sink;
        CHECK_THROWS_WITH(RunStreamWithThrowingDecoder(sink, std::runtime_error("decoder failed")), "decoder failed");
        CheckFinishedWithFailureError(sink, "decoder failed");
        // The rows committed before the failing line were delivered, and the lines read so far are counted.
        std::size_t rows = 0;
        for (const RowBatch &batch : sink.batches)
        {
            rows += batch.lines.size();
        }
        // The record that was still open when the decoder threw is delivered as well.
        CHECK(rows == 3);
        CHECK(sink.LastBatch().lastLineNumber == 4);
    }
    SECTION("an exception that is not a std::exception")
    {
        CountingSink sink;
        CHECK_THROWS(RunStreamWithThrowingDecoder(sink, NonStdException{42}));
        CheckFinishedWithFailureError(sink, "unknown exception");
    }
}

namespace
{

/** A streaming decoder for multi-line records: "head" starts a record, "  more" continues it and "boom" throws. */
class OpenRecordDecoder
{
public:
    internal::LineDecodeResult Decode(
        std::string_view line, internal::LineContext &ctx, std::vector<CompactLogValue> &out, std::string & /*errorOut*/
    )
    {
        out.clear();
        if (line == "boom")
        {
            throw std::runtime_error("producer failed");
        }
        if (line.starts_with(' '))
        {
            return internal::LineDecodeResult::Continue;
        }
        mTarget = ctx.keys.GetOrInsert("msg");
        ctx.ownedBytes.append(line);
        out.push_back(CompactLogValue::MakeOwnedString(0, static_cast<uint32_t>(line.size())).WithKey(mTarget));
        return internal::LineDecodeResult::Emit;
    }

    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return mTarget;
    }

private:
    KeyId mTarget = INVALID_KEY_ID;
};

/** A decoder whose first batch holds one open record and whose second batch throws. */
[[nodiscard]] std::size_t CountRows(const CountingSink &sink)
{
    std::size_t rows = 0;
    for (const RowBatch &batch : sink.batches)
    {
        rows += batch.lines.size();
    }
    return rows;
}

} // namespace

TEST_CASE("A failed parse still delivers the record that was open", "[batch_contract][failure]")
{
    SECTION("the static driver")
    {
        // The first batch holds the record "head" and ends in its continuation lines. The second batch throws, so the
        // record is still held when the parse fails.
        std::string bytes = "head\n";
        for (int i = 0; i < 12; ++i)
        {
            bytes += "  more continuation text\n";
        }
        bytes += "boom\n";
        auto source = MemorySource(bytes, "batch_contract_open_record_static.log");
        // With one thread, TBB takes the first batch through every stage before it reads the second, so the record is
        // held when the second batch throws.
        ParserOptions options;
        options.threads = 1;
        options.batchSizeBytes = 64;
        CountingSink sink;
        CHECK_THROWS_WITH(
            (internal::RunStaticParserPipeline<ScriptedLineDecoder<std::runtime_error>>(
                *source,
                sink,
                options,
                [] { return ScriptedLineDecoder<std::runtime_error>("boom", std::runtime_error("producer failed")); }
            )),
            "producer failed"
        );
        CheckFinishedWithFailureError(sink, "producer failed");
        CHECK(CountRows(sink) == 1);
    }
    SECTION("the streaming driver")
    {
        InMemoryBytesProducer producer("head\n  more\nboom\nlater\n", 4);
        StreamLineSource source("memory.log");
        OpenRecordDecoder decoder;
        CountingSink sink;
        CHECK_THROWS_WITH(
            internal::RunStreamingParseLoop(producer, source, decoder, sink, ParserOptions{}), "producer failed"
        );
        CheckFinishedWithFailureError(sink, "producer failed");
        CHECK(CountRows(sink) == 1);
    }
}

TEST_CASE("A cancelled operation finishes the sink as cancelled and goes on", "[batch_contract][failure]")
{
    SECTION("the static driver")
    {
        CountingSink sink;
        CHECK_THROWS_AS(RunStaticWithThrowingDecoder(sink, OperationCancelled("stop")), OperationCancelled);
        CHECK(sink.finished == 1);
        CHECK(sink.wasCancelled);
        CHECK_FALSE(sink.callAfterFinish);
    }
    SECTION("the streaming driver")
    {
        CountingSink sink;
        CHECK_THROWS_AS(RunStreamWithThrowingDecoder(sink, OperationCancelled("stop")), OperationCancelled);
        CHECK(sink.finished == 1);
        CHECK(sink.wasCancelled);
        CHECK_FALSE(sink.callAfterFinish);
    }
}

TEST_CASE("A sink that threw is not called again", "[batch_contract][failure]")
{
    SECTION("from OnBatch, in the streaming driver")
    {
        CountingSink sink(CountingSink::ThrowFrom::OnBatch);
        std::string bytes;
        for (int i = 0; i < 2000; ++i)
        {
            bytes += "line " + std::to_string(i) + "\n";
        }
        InMemoryBytesProducer producer(bytes, 4096);
        StreamLineSource source("memory.log");
        ThrowingLineDecoder<std::runtime_error> decoder(std::runtime_error("unused"));
        // 250 rows make a batch, so the second batch throws on the sink's second call.
        CHECK_THROWS_AS(internal::RunStreamingParseLoop(producer, source, decoder, sink, ParserOptions{}), BrokenPipe);
        CHECK(sink.batchCalls == 2);
        CHECK(sink.finishedCalls == 0);
    }
    SECTION("from OnBatch, in the static driver")
    {
        // The decoder finds no rows here, so the only batch is the last one, sent when the pipeline finishes.
        CountingSink sink(CountingSink::ThrowFrom::OnBatch, 1);
        std::string bytes;
        for (int i = 0; i < 2000; ++i)
        {
            bytes += "line " + std::to_string(i) + "\n";
        }
        auto source = MemorySource(bytes, "batch_contract_sink_throws.log");
        ParserOptions options;
        options.batchSizeBytes = 64;
        CHECK_THROWS_AS(
            (internal::RunStaticParserPipeline<ScriptedLineDecoder<std::runtime_error>>(
                *source,
                sink,
                options,
                [] { return ScriptedLineDecoder<std::runtime_error>("unused", std::runtime_error("unused")); }
            )),
            BrokenPipe
        );
        CHECK(sink.batchCalls == 1);
        CHECK(sink.finishedCalls == 0);
    }
    SECTION("from OnFinished")
    {
        CountingSink sink(CountingSink::ThrowFrom::OnFinished);
        InMemoryBytesProducer producer("one\ntwo\n", 4);
        StreamLineSource source("memory.log");
        ThrowingLineDecoder<std::runtime_error> decoder(std::runtime_error("unused"));
        CHECK_THROWS_AS(internal::RunStreamingParseLoop(producer, source, decoder, sink, ParserOptions{}), BrokenPipe);
        CHECK(sink.finishedCalls == 1);
        CHECK(sink.batchCalls >= 1);
    }
}

namespace
{

/**
 * Serves bytes up to an offset and then throws from Read while more bytes are left, as a producer does when its
 * connection or device fails in the middle of a stream.
 */
class ThrowingProducer final : public BytesProducer
{
public:
    ThrowingProducer(std::string bytes, std::size_t failAt, std::size_t chunkSize)
        : mBytes(std::move(bytes)), mFailAt(failAt), mChunkSize(chunkSize)
    {
    }

    std::size_t Read(std::span<char> buffer) override
    {
        if (mCursor >= mFailAt)
        {
            throw std::runtime_error("producer failed");
        }
        const std::size_t give = std::min({mFailAt - mCursor, buffer.size(), mChunkSize});
        std::copy_n(mBytes.data() + mCursor, give, buffer.data());
        mCursor += give;
        return give;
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
        return "throwing";
    }

private:
    std::string mBytes;
    std::size_t mFailAt;
    std::size_t mChunkSize;
    std::size_t mCursor = 0;
};

} // namespace

TEST_CASE(
    "A stream gives the same batches for every short read size from one byte", "[batch_contract][failure][short_reads]"
)
{
    const std::string jsonBytes = JsonInput();
    const std::string logfmtBytes = LogfmtInput();
    const std::string csvBytes = CsvInput();
    const std::string regexBytes = RegexInput();
    const loglib::FormatSpec regexFormat =
        RegexSpec({.pattern = R"(^(?<ts>\d+) (?<level>[A-Z]+) (?<msg>.*)$)"}, ContinuationMode::UntilNextHeader);

    const auto check = [](const loglib::FormatSpec &format, const std::string &bytes, const std::string &fileName) {
        RecordingSink reference;
        ParseAsFile(format, fileName, bytes, 4096, reference);
        const Observed expected = Observe(reference);
        for (std::size_t chunk = 1; chunk <= 48; ++chunk)
        {
            RecordingSink sink;
            ParseAsStream(format, bytes, chunk, sink);
            INFO(fileName << ", short read size " << chunk);
            CheckSame(Observe(sink), expected);
        }
    };
    check(JsonSpec(), jsonBytes, "short_reads.jsonl");
    check(LogfmtSpec(), logfmtBytes, "short_reads.log");
    check(CsvSpec(), csvBytes, "short_reads.csv");
    check(regexFormat, regexBytes, "short_reads_regex.log");
}

TEST_CASE("A producer that throws while streaming still finishes the sink once", "[batch_contract][failure][producer]")
{
    // The producer fails after 20 of 40 lines, with the rest of the stream still unread.
    std::string bytes;
    std::size_t failAt = 0;
    for (int i = 0; i < 40; ++i)
    {
        bytes += R"({"id":)" + std::to_string(i) + "}\n";
        if (i == 19)
        {
            failAt = bytes.size();
        }
    }

    for (const std::size_t chunk : {std::size_t{1}, std::size_t{7}, std::size_t{4096}})
    {
        CAPTURE(chunk);
        RecordingSink sink;
        sink.streamProducer = std::make_unique<ThrowingProducer>(bytes, failAt, chunk);
        sink.streamSource = std::make_unique<StreamLineSource>("memory.log");

        CHECK_THROWS_AS(
            ParseStream(*sink.streamProducer, *sink.streamSource, JsonSpec(), sink, ParserOptions{}), std::runtime_error
        );
        CHECK(sink.started == 1);
        CHECK(sink.finished == 1);
        // Every complete line read before the failure reached the sink, and nothing after it.
        CHECK(sink.RowCount() == 20);
        // The failure is reported to the sink as an error, and then it goes on to the caller.
        const std::vector<ParseError> errors = sink.Errors();
        REQUIRE(errors.size() == 1);
        CHECK(errors.front().message.contains("producer failed"));
    }
}
