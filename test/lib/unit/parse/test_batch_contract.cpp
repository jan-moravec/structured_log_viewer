#include <loglib_test/format_specs.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>

#include <loglib/config/column.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <numeric>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** A sink together with the source and producer its rows point into. */
struct Recording
{
    // The sink is declared last, so its batches are destroyed before the source.
    std::unique_ptr<FileLineSource> fileSource;
    std::unique_ptr<BytesProducer> streamProducer;
    std::unique_ptr<StreamLineSource> streamSource;
    CollectingSink sink;
};

/** Parses bytes in a format as a file, with a given batch size, and keeps the result for inspection. */
void ParseAsFile(
    const loglib::FormatSpec &format,
    const std::string &fileName,
    const std::string &bytes,
    std::size_t batchSizeBytes,
    Recording &run,
    unsigned int threads = 0
)
{
    run.fileSource = MemorySource(bytes, fileName);
    run.sink.fileSource = run.fileSource.get();
    ParserOptions options;
    options.batchSizeBytes = batchSizeBytes;
    options.threads = threads;
    ParseFile(*run.fileSource, format, run.sink, options);
}

/** Parses bytes in a format as a stream, delivered in chunks, and keeps the result for inspection. */
void ParseAsStream(
    const loglib::FormatSpec &format,
    const std::string &bytes,
    std::size_t chunkSize,
    Recording &run,
    const ParserOptions &options = {}
)
{
    run.streamProducer = std::make_unique<InMemoryBytesProducer>(bytes, chunkSize);
    run.streamSource = std::make_unique<StreamLineSource>("memory.log");
    ParseStream(*run.streamProducer, *run.streamSource, format, run.sink, options);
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
            Recording fileRun;
            ParseAsFile(*c.format, "batch_contract_lines.log", c.bytes, 0, fileRun);
            CHECK(fileRun.sink.finishedCalls == 1);
            CHECK(fileRun.sink.LastLineNumber() == c.lines);
            CHECK(fileRun.sink.RowCount() == c.rows);

            for (const std::size_t chunk : {std::size_t{1}, std::size_t{7}, std::string::npos})
            {
                Recording streamRun;
                ParseAsStream(*c.format, c.bytes, chunk, streamRun);
                INFO("chunk size " << chunk);
                CHECK(streamRun.sink.finishedCalls == 1);
                CHECK(streamRun.sink.LastLineNumber() == c.lines);
                CHECK(streamRun.sink.RowCount() == c.rows);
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
    Recording run;
    ParseAsStream(json, bytes, std::string::npos, run);
    REQUIRE(run.sink.RowCount() == 1);
    const LogLine &line = run.sink.batches.front().lines.front();
    const KeyId msg = run.sink.Keys().Find("msg");
    const KeyId note = run.sink.Keys().Find("note");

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
    run.streamSource->EvictBefore(line.LineId() + 1);
    CHECK(!line.PeekStringView(msg).has_value());
}

TEST_CASE("A stream counts an oversized line that it drops", "[batch_contract][line_count]")
{
    const std::string bytes = "{\"a\":1}\n" + std::string(200, 'x') + "\n{\"a\":3}\n";
    ParserOptions options;
    options.maxLineBytes = 64;
    Recording run;
    ParseAsStream(JsonSpec(), bytes, 16, run, options);

    CHECK(run.sink.LastLineNumber() == 3);
    CHECK(run.sink.RowCount() == 2);
    const auto errors = run.sink.Errors();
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
    Recording fileRun;
    ParseAsFile(JsonSpec(), "batch_contract_monotonic.jsonl", bytes, 4096, fileRun);
    Recording streamRun;
    ParseAsStream(JsonSpec(), bytes, 1000, streamRun);

    for (const CollectingSink *sink : {&fileRun.sink, &streamRun.sink})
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
[[nodiscard]] std::vector<std::string> DescribeRows(CollectingSink &sink)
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

[[nodiscard]] std::vector<std::string> NewKeysOf(const CollectingSink &sink)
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
[[nodiscard]] std::vector<std::string> RawLinesOf(const CollectingSink &sink)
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

[[nodiscard]] Observed Observe(CollectingSink &sink)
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
    Recording reference;
    ParseAsFile(format, fileName, bytes, 4096, reference);
    const Observed expected = Observe(reference.sink);
    CHECK(reference.sink.finishedCalls == 1);
    CHECK(expected.rows.size() > 10);

    for (const std::size_t batchSize : {std::size_t{64}, std::size_t{257}})
    {
        Recording run;
        ParseAsFile(format, fileName, bytes, batchSize, run);
        INFO("file, batch size " << batchSize);
        CheckSame(Observe(run.sink), expected);
    }
    // Every short read size from one byte, so a line break falls at every place in a read, then larger reads.
    std::vector<std::size_t> chunks(48);
    std::iota(chunks.begin(), chunks.end(), std::size_t{1});
    chunks.insert(chunks.end(), {64, 257, 4096});
    for (const std::size_t chunk : chunks)
    {
        Recording run;
        ParseAsStream(format, bytes, chunk, run);
        INFO("stream, chunk size " << chunk);
        CheckSame(Observe(run.sink), expected);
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

    Recording reference;
    ParseAsFile(CsvSpec(), "batch_contract_bad_header.csv", bytes, 4096, reference);
    const Observed expected = Observe(reference.sink);
    CHECK(expected.rows.empty());
    CHECK(expected.errors.size() == 1);
    CHECK(expected.newKeys.empty());

    for (const std::size_t chunk : {std::size_t{1}, std::size_t{4}, std::size_t{4096}})
    {
        Recording run;
        ParseAsStream(CsvSpec(), bytes, chunk, run);
        INFO("stream, chunk size " << chunk);
        // The file parse stops at the header, so only the last line number differs from the stream.
        const Observed actual = Observe(run.sink);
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
            Recording run;
            if (asFile)
            {
                ParseAsFile(format, "batch_contract_numeric.log", bytes, 4096, run);
            }
            else
            {
                ParseAsStream(format, bytes, 4096, run);
            }
            CHECK(run.sink.Errors().empty());
            const std::vector<std::string> rows = DescribeRows(run.sink);
            REQUIRE(rows.size() == 3);
            CHECK(rows[0].contains("msg=s:404\n    trace a\n    trace b;"));
            CHECK(rows[1].contains("msg=s:500;"));
            CHECK(rows[2].contains("msg=s:200\n    trace c;"));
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
        Recording fileRun;
        ParseAsFile(CsvSpec(), "batch_contract_declared.csv", bytes, 0, fileRun);
        Recording streamRun;
        ParseAsStream(CsvSpec(), bytes, 3, streamRun);
        const std::vector<std::string> expected = {"a", "b", "c"};
        CHECK(NewKeysOf(fileRun.sink) == expected);
        CHECK(NewKeysOf(streamRun.sink) == expected);
    }
    SECTION("a regex group that never matches still appears")
    {
        const loglib::FormatSpec format = RegexSpec({.pattern = R"(^(?<a>\d+)(?: (?<b>x))?$)"});
        const std::string bytes = "1\n2\n";
        Recording fileRun;
        ParseAsFile(format, "batch_contract_declared.log", bytes, 0, fileRun);
        Recording streamRun;
        ParseAsStream(format, bytes, 3, streamRun);
        for (const CollectingSink *sink : {&fileRun.sink, &streamRun.sink})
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
            Recording run;
            ParseAsFile(JsonSpec(), "batch_contract_order.jsonl", bytes, batchSize, run, 4);
            const std::vector<std::string> expected = {"z", "a", "m", "b"};
            CHECK(NewKeysOf(run.sink) == expected);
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
                Recording run;
                ParseAsFile(JsonSpec(), "batch_contract_numbers.jsonl", bytes, batchSize, run, threads);
                INFO("threads " << threads << ", batch size " << batchSize);
                CHECK(DescribeRows(run.sink) == expected);
            }
        }
    }
    SECTION("a stream")
    {
        Recording run;
        ParseAsStream(JsonSpec(), bytes, 5, run);
        CHECK(DescribeRows(run.sink) == expected);
    }
}
