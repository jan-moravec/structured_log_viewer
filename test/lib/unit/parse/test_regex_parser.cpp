#include <loglib_test/common.hpp>
#include <loglib_test/parse_only.hpp>

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/parse/regex_pattern_checks.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <test_common/log_line_debug.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/// The template that detection picks for the head of @p file, or nullopt.
std::optional<RegexTemplate> DetectTemplate(const std::filesystem::path &file)
{
    const RegexTemplate *found = RegexTemplateCatalog::Builtin().Detect(ReadProbeHead(file));
    return found != nullptr ? std::optional<RegexTemplate>(*found) : std::nullopt;
}

} // namespace

TEST_CASE("Regex format: detection finds a built-in template for two syslog lines", "[regex_parser]")
{
    const test_common::TempDir fileDir("file");
    // Two syslog lines: enough to trip PROBE_MIN_MATCHES = 2 and identify Syslog (RFC3164).
    const std::filesystem::path filePath = fileDir.Write(
        "regex_isvalid.log",
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Jun 27 01:47:20 host-b configd[17]: network changed\n"
    );

    const auto detected = DetectTemplate(filePath);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");
}

TEST_CASE("Regex format: detection rejects single-line files", "[regex_parser]")
{
    // One matched line is too brittle for auto-detect; the probe requires at least two non-blank lines.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath =
        fileDir.Write("regex_oneline.log", "Apr 28 04:02:03 host-a systemd: System starting\n");
    CHECK_FALSE(DetectTemplate(filePath).has_value());
}

TEST_CASE("Detection does not claim JSON files as regex", "[regex_parser]")
{
    // Auto-detect precedence: a file another probe claims must not also be claimed by Regex. JSON is the broadest
    // non-regex shape.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_rejects_json.log",
        R"({"level":"info","msg":"hello"})"
        "\n"
        R"({"level":"warn","msg":"world"})"
        "\n"
    );
    CHECK_FALSE(DetectTemplate(filePath).has_value());
    const auto format = DetectFormat(ReadProbeHead(filePath));
    REQUIRE(format.has_value());
    CHECK(format->format == loglib::LogFormat::Json);
}

TEST_CASE("Regex format: with an empty pattern surfaces one error", "[regex_parser]")
{
    // A regex parse with an empty pattern fails closed.
    // Parsing must not crash; it surfaces one error and ends cleanly.
    const loglib::FormatSpec format = RegexSpec(RegexSettings{});

    auto result = ParseSource(
        format,
        MemorySource(
            "Apr 28 04:02:03 host-a systemd: System starting\n"
            "Apr 28 04:02:04 host-a systemd: another line\n"
        )
    );
    REQUIRE(result.errors.size() == 1);
    CHECK(loglib::FormatParseError(result.errors[0]).contains("non-empty pattern"));
    CHECK(result.data.Lines().empty());
}

TEST_CASE("Regex format: unparsable pattern surfaces error", "[regex_parser]")
{
    const loglib::FormatSpec format = RegexSpec({.pattern = R"((?<a)"}); // dangling group

    auto result = ParseSource(format, MemorySource("anything\nat all\n"));
    REQUIRE(result.errors.size() == 1);
    CHECK(loglib::FormatParseError(result.errors[0]).contains("Pattern compile failed"));
    CHECK(result.data.Lines().empty());
}

TEST_CASE("Regex format: pattern without named groups surfaces error", "[regex_parser]")
{
    // Anonymous groups don't map to columns; refuse rather than
    // producing schemaless rows.
    const loglib::FormatSpec format = RegexSpec({.pattern = R"(^(\w+)\s+(.*)$)"});

    auto result = ParseSource(format, MemorySource("a b\nc d\n"));
    REQUIRE(result.errors.size() == 1);
    CHECK(loglib::FormatParseError(result.errors[0]).contains("named capture groups"));
    CHECK(result.data.Lines().empty());
}

TEST_CASE("Regex format: parses well-formed lines", "[regex_parser]")
{
    // Simple `LEVEL message` shape; named groups map to columns.
    const loglib::FormatSpec format = RegexSpec({.pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)"});

    auto result = ParseSource(format, MemorySource("info hello\nerror boom\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "level")) ==
        std::string_view{"info"}
    );
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "message")) ==
        std::string_view{"hello"}
    );
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "level")) ==
        std::string_view{"error"}
    );
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "message")) ==
        std::string_view{"boom"}
    );
}

TEST_CASE("Regex format: types numeric captures", "[regex_parser]")
{
    // `ClassifyBareScalar` promotes numeric / bool captures the
    // same way it does for CSV / logfmt bare cells.
    const loglib::FormatSpec format =
        RegexSpec({.pattern = R"(^(?<level>\w+)\s+(?<code>\d+)\s+(?<ratio>\S+)\s+(?<ok>\S+)$)"});

    auto result = ParseSource(
        format,
        MemorySource(
            "info 200 0.75 true\n"
            "warn 404 -1.5 false\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto &row0 = result.data.Lines()[0];
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row0, result.data.Keys(), "code")) == 200U);
    CHECK(std::get<double>(test_common::ValueByName(row0, result.data.Keys(), "ratio")) == Catch::Approx(0.75));
    CHECK(std::get<bool>(test_common::ValueByName(row0, result.data.Keys(), "ok")) == true);

    const auto &row1 = result.data.Lines()[1];
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row1, result.data.Keys(), "code")) == 404U);
    CHECK(std::get<double>(test_common::ValueByName(row1, result.data.Keys(), "ratio")) == Catch::Approx(-1.5));
    CHECK(std::get<bool>(test_common::ValueByName(row1, result.data.Keys(), "ok")) == false);
}

TEST_CASE("Regex format: non-matching lines surface as errors", "[regex_parser]")
{
    // Non-match is per-line; the rest of the file still parses.
    const loglib::FormatSpec format = RegexSpec({.pattern = R"(^(?<level>\w+):(?<message>.+)$)"});

    auto result = ParseSource(
        format,
        MemorySource(
            "info:hello\n"
            "this line does not match\n"
            "error:boom\n"
        )
    );
    REQUIRE(result.data.Lines().size() == 2);
    REQUIRE(result.errors.size() == 1);
    CHECK(loglib::FormatParseError(result.errors[0]).contains("line 2"));
    CHECK(loglib::FormatParseError(result.errors[0]).contains("did not match"));
}

TEST_CASE("Regex format: reports invalid UTF-8 for a pattern that turns on UTF mode", "[regex_parser]")
{
    // A leading (*UTF) makes the pattern a UTF pattern. A line that is not valid UTF-8 must give an error for that line
    // and not be read as if it were valid.
    const loglib::FormatSpec format = RegexSpec({.pattern = R"((*UTF)^(?<level>\w+):(?<message>.+)$)"});

    auto result = ParseSource(
        format,
        MemorySource(
            "info:na\xc3\xafve\n"
            "warn:bad \xc3\x28 byte\n"
            "error:boom\n"
        )
    );
    REQUIRE(result.data.Lines().size() == 2);
    REQUIRE(result.errors.size() == 1);
    CHECK(loglib::FormatParseError(result.errors[0]).contains("line 2"));
    CHECK(loglib::FormatParseError(result.errors[0]).contains("UTF-8"));
}

TEST_CASE("Regex format: optional unmatched groups -> monostate", "[regex_parser]")
{
    // `pid` is optional: absent on line 1, present on line 2.
    // Captures that didn't participate in the match drop to
    // monostate (not the empty string), matching CSV's "missing
    // trailing cell" behaviour.
    const loglib::FormatSpec format =
        RegexSpec({.pattern = R"(^(?<program>\w+)(?:\[(?<pid>\d+)\])?:\s+(?<message>.*)$)"});

    auto result = ParseSource(
        format,
        MemorySource(
            "systemd: System starting\n"
            "configd[17]: network changed\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto &row0 = result.data.Lines()[0];
    CHECK(AsStringView(test_common::ValueByName(row0, result.data.Keys(), "program")) == std::string_view{"systemd"});
    CHECK(std::holds_alternative<std::monostate>(test_common::ValueByName(row0, result.data.Keys(), "pid")));
    CHECK_FALSE(test_common::ToMap(row0, result.data.Keys()).contains("pid"));

    const auto &row1 = result.data.Lines()[1];
    CHECK(AsStringView(test_common::ValueByName(row1, result.data.Keys(), "program")) == std::string_view{"configd"});
    CHECK(std::get<std::uint64_t>(test_common::ValueByName(row1, result.data.Keys(), "pid")) == 17U);
}

TEST_CASE("Regex format: auto-detect through ParseFile picks the matched template", "[regex_parser]")
{
    // End-to-end: `loglib_test::ParseFile(path)` runs the full auto-
    // detect loop, including the Regex special case. Two syslog-
    // shaped lines with no header.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_e2e.log",
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Apr 28 04:02:04 host-b CRON[1234]: (root) CMD (test)\n"
    );

    auto result = ParseFile(filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    // Columns from the syslog template.
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "hostname")) ==
        std::string_view{"host-a"}
    );
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "program")) ==
        std::string_view{"systemd"}
    );
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "hostname")) ==
        std::string_view{"host-b"}
    );
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "program")) ==
        std::string_view{"CRON"}
    );
    CHECK(
        std::get<std::uint64_t>(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "pid")) == 1234U
    );
}

TEST_CASE("Regex format: does not steal JSON / CSV files", "[regex_parser]")
{
    // Regression: auto-detect order is JSON to logfmt to CSV to
    // Regex. A two-line JSON file must come out as JSON — Regex
    // is the *last* fallback, so we'd see syslog-style columns
    // if the order ever drifted.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_precedence.log",
        R"({"level":"info","msg":"hello"})"
        "\n"
        R"({"level":"warn","msg":"world"})"
        "\n"
    );

    auto result = ParseFile(filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    // If Regex had won, there'd be no `level` JSON column.
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "level")) ==
        std::string_view{"info"}
    );
}

TEST_CASE("Regex format: captures named groups as values", "[regex_parser]")
{
    const loglib::FormatSpec format = RegexSpec({.pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)"});

    auto result = ParseSource(format, MemorySource("info hello world\n"));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const auto &line = result.data.Lines()[0];
    CHECK(AsStringView(test_common::ValueByName(line, result.data.Keys(), "level")) == std::string_view{"info"});
    CHECK(
        AsStringView(test_common::ValueByName(line, result.data.Keys(), "message")) == std::string_view{"hello world"}
    );
}

TEST_CASE("Regex format: auto-detect and parse handle a UTF-8 BOM", "[regex_parser]")
{
    // Some editors (Notepad, older PowerShell) prepend a UTF-8 BOM
    // to log files. Without the BOM strip the `^date` anchor in
    // every built-in template fails at byte 0 of line 1 and both
    // auto-detect and parse silently refuse the file. After the
    // fix detection claims the file *and* the first
    // line emits a row (not a `did not match` error).
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_bom.log",
        "\xEF\xBB\xBF"
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Apr 28 04:02:04 host-a systemd: another line\n"
    );

    const auto detected = DetectTemplate(filePath);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");

    auto result = ParseFile(filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(
        AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "hostname")) ==
        std::string_view{"host-a"}
    );
}

TEST_CASE("Regex format: surfaces columns in pattern-source order", "[regex_parser]")
{
    // PCRE2's name table returns groups alphabetically, but
    // `LogTable`'s column order follows `KeyIndex` allocation
    // order — so we deliberately intern named groups by their
    // pattern-source index. A pattern with `message` declared
    // before `level` must intern `message` first, not the
    // alphabetical permutation.
    const loglib::FormatSpec format = RegexSpec({.pattern = R"(^(?<message>[^|]*)\|(?<level>\w+)$)"});

    auto result = ParseSource(format, MemorySource("hello world|info\n"));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const KeyId messageKey = result.data.Keys().Find("message");
    const KeyId levelKey = result.data.Keys().Find("level");
    REQUIRE(messageKey != INVALID_KEY_ID);
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK(messageKey < levelKey);
}

namespace
{

/// `ParseSink` that records every emitted batch verbatim so
/// the test can assert on `newKeys`. Owns its `KeyIndex` so the
/// streaming parser interns into a sink-local index rather than
/// mutating a shared one.
struct CollectingStreamSink final : loglib::ParseSink
{
    loglib::KeyIndex keys;
    std::vector<loglib::RowBatch> batches;
    bool finished = false;
    bool finishedCancelled = false;

    loglib::KeyIndex &Keys() override
    {
        return keys;
    }
    void OnBatch(loglib::RowBatch batch) override
    {
        batches.push_back(std::move(batch));
    }
    void OnFinished(bool cancelled) override
    {
        finished = true;
        finishedCancelled = cancelled;
    }
};

} // namespace

// The pattern's named capture groups are interned into `KeyIndex` before
// `RunStreamingParseLoop` starts. The parser passes them as declared keys, so
// the first batch announces them in `newKeys` and `LogTable::AppendBatch`
// creates the columns. Without that, streaming regex sessions would ingest
// rows with no visible columns.
TEST_CASE("Regex format: streaming surfaces named-group columns via newKeys", "[regex_parser]")
{
    using namespace loglib;

    const loglib::FormatSpec format = RegexSpec({.pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)"});

    const std::string payload = "info hello\n"
                                "warn world\n"
                                "error boom\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));

    CollectingStreamSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);
    CHECK_FALSE(sink.finishedCancelled);

    // `level` and `message` must appear in the union of `newKeys`
    // across all emitted batches; without the baseline fix both
    // lists would be empty.
    std::vector<std::string> announcedKeys;
    for (const auto &batch : sink.batches)
    {
        for (const auto &key : batch.newKeys)
        {
            announcedKeys.push_back(key);
        }
    }
    CHECK(std::ranges::find(announcedKeys, "level") != announcedKeys.end());
    CHECK(std::ranges::find(announcedKeys, "message") != announcedKeys.end());

    // Sanity: rows carry the captured values, showing the
    // regression is in new-key surfacing rather than parsing.
    size_t totalLines = 0;
    for (const auto &batch : sink.batches)
    {
        totalLines += batch.lines.size();
    }
    CHECK(totalLines == 3);
}

namespace
{

/// Aggregate the per-batch errors a `CollectingStreamSink`
/// captured into one flat list so the error-path streaming tests
/// below can assert on the message the parser produced without
/// hard-coding a batch index. The failure mode a caller cares
/// about is "did the streaming pipeline surface this error at
/// all" — the batch boundary the coalescer picked is an
/// implementation detail.
std::vector<loglib::ParseError> FlattenSinkErrors(const CollectingStreamSink &sink)
{
    std::vector<loglib::ParseError> all;
    for (const auto &batch : sink.batches)
    {
        for (const auto &err : batch.errors)
        {
            all.push_back(err);
        }
    }
    return all;
}

/// Drive `ParseStream` with a regex spec
/// with @p pattern and a two-line payload, then return the
/// collected errors. Wraps the boilerplate the three streaming
/// error tests need so each test case reads as a single assertion
/// block. The payload text is irrelevant on the error paths —
/// they fail before any line is decoded — but keeping it varied
/// makes it obvious in stack traces which test tripped.
std::vector<loglib::ParseError> RunStreamingParseCollectingErrors(std::string_view pattern, std::string_view payload)
{
    const loglib::FormatSpec format = RegexSpec({.pattern = std::string{pattern}});
    InMemoryBytesProducer producer(std::string{payload});
    StreamLineSource source(std::filesystem::path("regex_stream_error.log"));
    CollectingStreamSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});
    REQUIRE(sink.finished);
    return FlattenSinkErrors(sink);
}

} // namespace

TEST_CASE("Regex format: streaming with empty pattern surfaces error", "[regex_parser]")
{
    // Streaming counterpart of the static-path "default-constructed
    // parse without pattern surfaces error" case. The default ctor
    // means "read pattern from options"; without a
    // `LogConfiguration` on the options the resolved pattern is
    // empty and the parser must fail closed before decoding any
    // line. The streaming overload reports this error through
    // `EmitErrorAndFinish`.
    const loglib::FormatSpec format = RegexSpec(RegexSettings{});
    InMemoryBytesProducer producer("one\ntwo\n");
    StreamLineSource source(std::filesystem::path("regex_stream_empty_pattern.log"));
    CollectingStreamSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);
    CHECK_FALSE(sink.finishedCancelled);
    const auto errors = FlattenSinkErrors(sink);
    REQUIRE(errors.size() == 1);
    CHECK(loglib::FormatParseError(errors[0]).contains("non-empty pattern"));
}

TEST_CASE("Regex format: streaming with unparsable pattern surfaces error", "[regex_parser]")
{
    // Dangling group `(?<a` fails PCRE2 compile; the compile error
    // must be forwarded through the streaming sink verbatim
    // (fmt-formatted "Pattern compile failed at offset ..." from
    // `CompiledPattern::Compile`) rather than crashing the
    // pipeline or eating the message.
    const auto errors = RunStreamingParseCollectingErrors(R"((?<a)", "one\ntwo\n");
    REQUIRE(errors.size() == 1);
    CHECK(loglib::FormatParseError(errors[0]).contains("Pattern compile failed"));
}

TEST_CASE("Regex format: streaming with anonymous groups only surfaces error", "[regex_parser]")
{
    // Anonymous groups don't map to columns. Same guarantee the
    // static path already exercises: refuse before running the
    // decoder so callers see a clear error rather than a stream
    // of "did not match" per line (which is what would happen if
    // the guard was ever removed).
    const auto errors = RunStreamingParseCollectingErrors(R"(^(\w+)\s+(.*)$)", "info hello\nwarn world\n");
    REQUIRE(errors.size() == 1);
    CHECK(loglib::FormatParseError(errors[0]).contains("named capture groups"));
}

TEST_CASE(
    "Regex format: streaming: indented continuation folds into the last named group",
    "[regex_parser][stream_line_source][multiline]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate extra{
        .name = "test-indented-multiline",
        .regex = {.pattern = pattern, .headerAnchor = ""},
        .continuation = ContinuationMode::Indented,
        .sampleLines = {"info hello"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    const loglib::FormatSpec format = RegexSpec(extra.regex, extra.continuation);

    const std::string payload = "error boom\n"
                                "\tat com.example.Foo.bar(Foo.java:42)\n"
                                "\tat com.example.Baz.qux(Baz.java:7)\n"
                                "info recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingStreamSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);
    CHECK_FALSE(sink.finishedCancelled);

    std::vector<LogLine *> lines;
    for (auto &b : sink.batches)
    {
        for (auto &l : b.lines)
        {
            lines.push_back(&l);
        }
    }
    REQUIRE(lines.size() == 2);

    const KeyId kMessage = sink.keys.Find("message");
    REQUIRE(kMessage != INVALID_KEY_ID);
    const LogValue v0 = lines[0]->Value(kMessage);
    const LogValue v1 = lines[1]->Value(kMessage);
    const auto m0 = AsStringView(v0);
    const auto m1 = AsStringView(v1);
    REQUIRE(m0.has_value());
    REQUIRE(m1.has_value());

    CHECK(
        *m0 == "boom\n"
               "\tat com.example.Foo.bar(Foo.java:42)\n"
               "\tat com.example.Baz.qux(Baz.java:7)"
    );
    CHECK(*m1 == "recovered");

    const std::string raw0 = source.RawLine(lines[0]->LineId());
    CHECK(raw0.contains("error boom"));
    CHECK(raw0.contains("Foo.java:42"));
    CHECK(raw0.contains("Baz.java:7"));
}

TEST_CASE(
    "Regex format: streaming: blank line between header and continuation stays in RawLine, not in field",
    "[regex_parser][stream_line_source][multiline]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate extra{
        .name = "test-stream-multiline-blank",
        .regex = {.pattern = pattern, .headerAnchor = ""},
        .continuation = ContinuationMode::Indented,
        .sampleLines = {"info hello"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    const loglib::FormatSpec format = RegexSpec(extra.regex, extra.continuation);

    const std::string payload = "error boom\n"
                                "\n"
                                "\tat com.example.Foo.bar(Foo.java:42)\n"
                                "\n"
                                "info recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingStreamSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);

    std::vector<LogLine *> lines;
    for (auto &b : sink.batches)
    {
        for (auto &l : b.lines)
        {
            lines.push_back(&l);
        }
    }
    REQUIRE(lines.size() == 2);

    const KeyId kMessage = sink.keys.Find("message");
    REQUIRE(kMessage != INVALID_KEY_ID);
    const LogValue v0 = lines[0]->Value(kMessage);
    const auto m0 = AsStringView(v0);
    REQUIRE(m0.has_value());
    CHECK(*m0 == "boom\n\tat com.example.Foo.bar(Foo.java:42)");

    const std::string raw0 = source.RawLine(lines[0]->LineId());
    CHECK(raw0.contains("boom\n\n\tat"));
    CHECK_FALSE(raw0.contains("info recovered"));
    CHECK_FALSE(raw0.ends_with('\n'));

    const std::string raw1 = source.RawLine(lines[1]->LineId());
    CHECK(raw1 == "info recovered");
}

TEST_CASE(
    "Regex format: streaming: UntilNextHeader folds non-matching lines into the last named group",
    "[regex_parser][stream_line_source][multiline]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^\[(?<level>\w+)\]\s+(?<message>.*)$)";
    const RegexTemplate extra{
        .name = "test-header-multiline",
        .regex = {.pattern = pattern, .headerAnchor = ""},
        .continuation = ContinuationMode::UntilNextHeader,
        .sampleLines = {"[ERROR] boom"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    const loglib::FormatSpec format = RegexSpec(extra.regex, extra.continuation);

    const std::string payload = "[ERROR] boom\n"
                                "Traceback (most recent call last):\n"
                                "During handling of the above exception, another exception occurred:\n"
                                "  File \"a.py\", line 7\n"
                                "[INFO] recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingStreamSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);

    std::vector<LogLine *> lines;
    for (auto &b : sink.batches)
    {
        for (auto &l : b.lines)
        {
            lines.push_back(&l);
        }
    }
    REQUIRE(lines.size() == 2);

    const KeyId kMessage = sink.keys.Find("message");
    REQUIRE(kMessage != INVALID_KEY_ID);
    const LogValue v0 = lines[0]->Value(kMessage);
    const auto m0 = AsStringView(v0);
    REQUIRE(m0.has_value());
    CHECK(m0->contains("Traceback"));
    CHECK(m0->contains("During handling"));
    CHECK(m0->contains("a.py"));
}

TEST_CASE(
    "Regex format: streaming: template without continuationMode keeps shipped single-line behaviour",
    "[regex_parser][stream_line_source][multiline]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate extra{
        .name = "test-legacy-singleline",
        .regex = {.pattern = pattern, .headerAnchor = ""},
        .continuation = ContinuationMode::None,
        .sampleLines = {"info hello"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    const loglib::FormatSpec format = RegexSpec(extra.regex, extra.continuation);

    const std::string payload = "error boom\n"
                                "\tat com.example.Foo.bar(Foo.java:42)\n"
                                "info recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingStreamSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);

    std::vector<LogLine *> lines;
    std::vector<loglib::ParseError> errors;
    for (auto &b : sink.batches)
    {
        for (auto &l : b.lines)
        {
            lines.push_back(&l);
        }
        errors.insert(errors.end(), b.errors.begin(), b.errors.end());
    }
    CHECK(lines.size() == 2);
    CHECK(errors.size() == 1);
}

TEST_CASE(
    "Regex format: file: indented continuations fold into the last named group via ParseFile",
    "[regex_parser][file_line_source][multiline]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate extra{
        .name = "test-static-indented",
        .regex = {.pattern = pattern, .headerAnchor = ""},
        .continuation = ContinuationMode::Indented,
        .sampleLines = {"info hello"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    const loglib::FormatSpec format = RegexSpec(extra.regex, extra.continuation);

    auto result = ParseSource(
        format,
        MemorySource(
            "error boom\n"
            "\tat com.example.Foo.bar(Foo.java:42)\n"
            "\tat com.example.Baz.qux(Baz.java:7)\n"
            "info recovered\n"
        )
    );
    for (const auto &e : result.errors)
    {
        UNSCOPED_INFO("parse error: " << loglib::FormatParseError(e));
    }
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const KeyId kMessage = result.data.Keys().Find("message");
    REQUIRE(kMessage != INVALID_KEY_ID);

    const auto &lines = result.data.Lines();
    const LogValue v0 = lines[0].Value(kMessage);
    const LogValue v1 = lines[1].Value(kMessage);
    const auto m0 = AsStringView(v0);
    const auto m1 = AsStringView(v1);
    REQUIRE(m0.has_value());
    REQUIRE(m1.has_value());
    CHECK(
        *m0 == "boom\n"
               "\tat com.example.Foo.bar(Foo.java:42)\n"
               "\tat com.example.Baz.qux(Baz.java:7)"
    );
    CHECK(*m1 == "recovered");
}

TEST_CASE(
    "Regex format: file: a continuation line in the next batch joins the open record via ParseFile",
    "[regex_parser][file_line_source][multiline]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate extra{
        .name = "test-static-crossbatch",
        .regex = {.pattern = pattern, .headerAnchor = ""},
        .continuation = ContinuationMode::Indented,
        .sampleLines = {"info hello"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    ParserOptions options;
    options.batchSizeBytes = 32; // Force a cross-batch continuation.

    std::string fileText = "error boom\n"
                           "\tat com.example.Foo.bar(Foo.java:42)\n"
                           "\tat com.example.Baz.qux(Baz.java:7)\n"
                           "\tat com.example.Wibble.wobble(Wibble.java:99)\n"
                           "info recovered\n";

    auto source = MemorySource(fileText);
    FileLineSource *sourcePtr = source.get();
    loglib_test::BufferingSink sink(std::move(source));

    ParseFile(*sourcePtr, RegexSpec(extra.regex, extra.continuation), sink, options);

    auto data = sink.TakeData();
    const auto errors = sink.TakeErrors();
    for (const auto &e : errors)
    {
        UNSCOPED_INFO("parse error: " << loglib::FormatParseError(e));
    }
    REQUIRE(errors.empty());
    REQUIRE(data.Lines().size() == 2);

    const KeyId kMessage = data.Keys().Find("message");
    REQUIRE(kMessage != INVALID_KEY_ID);

    const LogValue v0 = data.Lines()[0].Value(kMessage);
    const auto m0 = AsStringView(v0);
    REQUIRE(m0.has_value());
    CHECK(m0->contains("boom"));
    CHECK(m0->contains("Foo.java:42"));
    CHECK(m0->contains("Baz.java:7"));
    CHECK(m0->contains("Wibble.java:99"));

    const FileLineSource &parsedFile = *sourcePtr;
    REQUIRE(parsedFile.LineCount() == 5);
    CHECK(parsedFile.RawLine(1) == "\tat com.example.Foo.bar(Foo.java:42)");
    CHECK(parsedFile.RawLine(2) == "\tat com.example.Baz.qux(Baz.java:7)");
    CHECK(parsedFile.RawLine(3) == "\tat com.example.Wibble.wobble(Wibble.java:99)");
    CHECK(parsedFile.RawLine(4) == "info recovered");

    const std::string joined = sourcePtr->RawLine(data.Lines()[0].LineId());
    CHECK(joined.contains("error boom"));
    CHECK(joined.contains("Foo.java:42"));
    CHECK(joined.contains("Wibble.java:99"));
    CHECK_FALSE(joined.contains("info recovered"));

    const std::string secondRaw = sourcePtr->RawLine(data.Lines()[1].LineId());
    CHECK(secondRaw == "info recovered");
}

TEST_CASE(
    "Regex format: file: blank line inside cross-batch leading continuations stays in the record's span",
    "[regex_parser][file_line_source][multiline][cross_batch]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate extra{
        .name = "test-crossbatch-blank-leading",
        .regex = {.pattern = pattern, .headerAnchor = ""},
        .continuation = ContinuationMode::Indented,
        .sampleLines = {"info hello"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    ParserOptions options;
    options.batchSizeBytes = 16;

    std::string fileText = "error boom\n"
                           "\n"
                           "\tat com.example.Foo.bar(Foo.java:42)\n"
                           "info recovered\n";

    auto source = MemorySource(fileText);
    FileLineSource *sourcePtr = source.get();
    loglib_test::BufferingSink sink(std::move(source));

    ParseFile(*sourcePtr, RegexSpec(extra.regex, extra.continuation), sink, options);

    auto data = sink.TakeData();
    const auto errors = sink.TakeErrors();
    for (const auto &e : errors)
    {
        UNSCOPED_INFO("parse error: " << loglib::FormatParseError(e));
    }
    REQUIRE(errors.empty());
    REQUIRE(data.Lines().size() == 2);

    const FileLineSource &parsedFile = *sourcePtr;
    REQUIRE(parsedFile.LineCount() == 4);
    CHECK(parsedFile.RawLine(1).empty());
    CHECK(parsedFile.RawLine(2) == "\tat com.example.Foo.bar(Foo.java:42)");
    CHECK(parsedFile.RawLine(3) == "info recovered");

    const std::string joined = sourcePtr->RawLine(data.Lines()[0].LineId());
    CHECK(joined.contains("error boom"));
    CHECK(joined.contains("Foo.java:42"));
    CHECK(joined.contains("boom\n\n\tat"));
    CHECK_FALSE(joined.contains("info recovered"));

    const KeyId kMessage = data.Keys().Find("message");
    REQUIRE(kMessage != INVALID_KEY_ID);
    const LogValue v0 = data.Lines()[0].Value(kMessage);
    const auto m0 = AsStringView(v0);
    REQUIRE(m0.has_value());
    CHECK(m0->contains("boom"));
    CHECK(m0->contains("Foo.java:42"));
}

TEST_CASE(
    "Regex format: file: leading blanks followed by a fresh header are not attached to the open record",
    "[regex_parser][file_line_source][multiline][cross_batch]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate extra{
        .name = "test-crossbatch-blank-no-cont",
        .regex = {.pattern = pattern, .headerAnchor = ""},
        .continuation = ContinuationMode::Indented,
        .sampleLines = {"info hello"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    ParserOptions options;
    options.batchSizeBytes = 16;

    std::string fileText = "error boom\n"
                           "\n"
                           "info recovered\n";

    auto source = MemorySource(fileText);
    FileLineSource *sourcePtr = source.get();
    loglib_test::BufferingSink sink(std::move(source));

    ParseFile(*sourcePtr, RegexSpec(extra.regex, extra.continuation), sink, options);

    auto data = sink.TakeData();
    const auto errors = sink.TakeErrors();
    REQUIRE(errors.empty());
    REQUIRE(data.Lines().size() == 2);

    const std::string firstRaw = sourcePtr->RawLine(data.Lines()[0].LineId());
    CHECK(firstRaw == "error boom");
    const std::string secondRaw = sourcePtr->RawLine(data.Lines()[1].LineId());
    CHECK(secondRaw == "info recovered");
}

TEST_CASE("Regex format: ValidateRegexPattern rejects empty pattern", "[regex_parser]")
{
    // GUI pre-flight: the Network Stream dialog calls this before
    // wiring up a live tail so the user sees the "non-empty
    // pattern" error next to the field, not on the first inbound
    // byte. Message must match the parser's runtime error so both
    // surfaces read identically.
    const auto checked = ValidateRegexPattern("");
    REQUIRE_FALSE(checked.has_value());
    CHECK_FALSE(checked.error().offset.has_value());
    CHECK(checked.error().message.contains("non-empty pattern"));
}

TEST_CASE("Regex format: ValidateRegexPattern rejects patterns that fail to compile", "[regex_parser]")
{
    // A dangling `(?<a` is the simplest PCRE2 syntax error that
    // fits on one line; the surfaced message must include the
    // "Pattern compile failed" prefix `CompiledPattern::Compile`
    // produces so error text stays uniform across the parse-time
    // and pre-flight surfaces.
    const auto checked = ValidateRegexPattern(R"((?<a)");
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().offset.has_value());
    CHECK(checked.error().message.contains("Pattern compile failed"));
}

TEST_CASE("Regex format: ValidateRegexPattern rejects patterns without named groups", "[regex_parser]")
{
    // Anonymous groups don't map to columns; ValidateRegexPattern
    // uses the same "no named groups" guard the parser does. The
    // editor blocks Save on this before the user gets to run the
    // template through a real file.
    const auto checked = ValidateRegexPattern(R"(^(\w+)\s+(.*)$)");
    REQUIRE_FALSE(checked.has_value());
    CHECK_FALSE(checked.error().offset.has_value());
    CHECK(checked.error().message.contains("named capture groups"));
}

TEST_CASE("Regex format: ValidateRegexPattern accepts valid patterns", "[regex_parser]")
{
    CHECK(ValidateRegexPattern(R"(^(?<level>\w+)\s+(?<message>.*)$)").has_value());
}

TEST_CASE("Regex format: PatternMatchesLine returns false for empty pattern", "[regex_parser]")
{
    // The Validate button in the regex editor calls this on every
    // sample line; an empty pattern is a common intermediate
    // state during editing. It must fail closed rather than crash
    // or accept every input (which would show a misleading tick
    // in the UI).
    CHECK_FALSE(PatternMatchesLine("", "any line"));
}

TEST_CASE("Regex format: PatternMatchesLine returns false on compile failure", "[regex_parser]")
{
    // Same intermediate state as above: mid-typed dangling group.
    // The one-off compile is discarded silently — callers wanting
    // the compile error text call `ValidateRegexPattern` first.
    CHECK_FALSE(PatternMatchesLine(R"((?<a)", "any line"));
}

TEST_CASE("Regex format: PatternMatchesLine returns true only on a full anchored match", "[regex_parser]")
{
    // Anchored full-match semantics mirror the auto-detect probe
    // (`MatchesFullyForProbe`): "matches" means "a regex parse
    // would emit a row for this line", never "the pattern appears
    // somewhere in the line". Regression guard for
    // `PCRE2_ANCHORED | PCRE2_ENDANCHORED` staying paired across
    // future refactors. A substring-only match must fail; a full
    // match must pass; a truly non-matching line must fail.
    constexpr std::string_view PATTERN = R"(^USER\s+(?<id>\d+)$)";
    CHECK(PatternMatchesLine(PATTERN, "USER 42"));
    CHECK_FALSE(PatternMatchesLine(PATTERN, "prefix USER 42 suffix"));
    CHECK_FALSE(PatternMatchesLine(PATTERN, "USER not-a-number"));
}

TEST_CASE("Regex format: detection finds nothing in a missing file", "[regex_parser]")
{
    // ReadProbeHead gives an empty head for a path that cannot be opened, and detection finds nothing in it. A refactor
    // that dropped the check would start detecting formats for paths that do not exist.
    const std::filesystem::path missing = std::filesystem::temp_directory_path() / "regex_parser_missing_file_test.log";
    std::filesystem::remove(missing);
    REQUIRE_FALSE(std::filesystem::exists(missing));
    CHECK_FALSE(DetectTemplate(missing).has_value());
}

TEST_CASE("Regex format: leaves optional groups that did not match empty", "[regex_parser]")
{
    // Optional groups that didn't participate in the match land
    // as monostate. The syslog-style optional `[pid]` group is
    // the natural fixture: line 1 leaves `pid` absent, line 2
    // fills it.
    const loglib::FormatSpec format =
        RegexSpec({.pattern = R"(^(?<program>\w+)(?:\[(?<pid>\d+)\])?:\s+(?<message>.*)$)"});

    auto result = ParseSource(
        format,
        MemorySource(
            "systemd: System starting\n"
            "configd[17]: network changed\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto &row0 = result.data.Lines()[0];
    CHECK(AsStringView(test_common::ValueByName(row0, result.data.Keys(), "program")) == std::string_view{"systemd"});
    CHECK(
        AsStringView(test_common::ValueByName(row0, result.data.Keys(), "message")) ==
        std::string_view{"System starting"}
    );
    CHECK(std::holds_alternative<std::monostate>(test_common::ValueByName(row0, result.data.Keys(), "pid")));

    const auto &row1 = result.data.Lines()[1];
    CHECK(AsStringView(test_common::ValueByName(row1, result.data.Keys(), "program")) == std::string_view{"configd"});
    CHECK(
        AsStringView(test_common::ValueByName(row1, result.data.Keys(), "message")) ==
        std::string_view{"network changed"}
    );
    CHECK_FALSE(std::holds_alternative<std::monostate>(test_common::ValueByName(row1, result.data.Keys(), "pid")));
}

TEST_CASE(
    "the regex format: headerAnchor overrides the header probe (streaming)", "[regex_parser][multiline][header_anchor]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<ts>\d{4}-\d{2}-\d{2})\s+(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate anchored{
        .name = "test-header-anchor-streaming",
        .regex = {.pattern = pattern, .headerAnchor = R"(^\d{4}-)"},
        .continuation = ContinuationMode::UntilNextHeader,
        .sampleLines = {"2026-01-01 INFO ok"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    const loglib::FormatSpec format = RegexSpec(anchored.regex, anchored.continuation);

    const std::string payload = "2026-01-01 ERROR boom\n"
                                "Traceback (most recent call last):\n"
                                "  File \"a.py\", line 7\n"
                                "During handling of the above exception, another exception occurred:\n"
                                "2026-01-02 INFO recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("anchor_stream.log"));
    CollectingStreamSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);
    CHECK(FlattenSinkErrors(sink).empty());

    std::vector<LogLine *> lines;
    for (auto &b : sink.batches)
    {
        for (auto &l : b.lines)
        {
            lines.push_back(&l);
        }
    }
    REQUIRE(lines.size() == 2);

    const KeyId kMessage = sink.keys.Find("message");
    REQUIRE(kMessage != INVALID_KEY_ID);
    const LogValue v0 = lines[0]->Value(kMessage);
    const auto m0 = AsStringView(v0);
    REQUIRE(m0.has_value());
    CHECK(m0->contains("boom"));
    CHECK(m0->contains("Traceback"));
    CHECK(m0->contains("a.py"));
    CHECK(m0->contains("During handling"));

    const LogValue v1 = lines[1]->Value(kMessage);
    const auto m1 = AsStringView(v1);
    REQUIRE(m1.has_value());
    CHECK(*m1 == "recovered");
}

TEST_CASE(
    "the regex format: headerAnchor overrides the header probe (static, cross-batch)",
    "[regex_parser][multiline][header_anchor]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<ts>\d{4}-\d{2}-\d{2})\s+(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate anchored{
        .name = "test-header-anchor-static",
        .regex = {.pattern = pattern, .headerAnchor = R"(^\d{4}-)"},
        .continuation = ContinuationMode::UntilNextHeader,
        .sampleLines = {"2026-01-01 INFO ok"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    ParserOptions options;
    options.batchSizeBytes = 24;

    std::string fileText = "2026-01-01 ERROR boom\n"
                           "Traceback (most recent call last):\n"
                           "  File \"a.py\", line 7\n"
                           "During handling of the above exception, another exception occurred:\n"
                           "  File \"b.py\", line 9\n"
                           "2026-01-02 INFO recovered\n";

    auto source = MemorySource(fileText);
    FileLineSource *sourcePtr = source.get();
    loglib_test::BufferingSink sink(std::move(source));

    ParseFile(*sourcePtr, RegexSpec(anchored.regex, anchored.continuation), sink, options);

    LogData data = sink.TakeData();
    const std::vector<loglib::ParseError> errors = sink.TakeErrors();
    for (const auto &e : errors)
    {
        UNSCOPED_INFO("parse error: " << loglib::FormatParseError(e));
    }
    REQUIRE(errors.empty());
    REQUIRE(data.Lines().size() == 2);

    const KeyId kMessage = data.Keys().Find("message");
    REQUIRE(kMessage != INVALID_KEY_ID);
    const LogValue v0 = data.Lines()[0].Value(kMessage);
    const auto m0 = AsStringView(v0);
    REQUIRE(m0.has_value());
    CHECK(m0->contains("boom"));
    CHECK(m0->contains("Traceback"));
    CHECK(m0->contains("a.py"));
    CHECK(m0->contains("During handling"));
    CHECK(m0->contains("b.py"));
}

TEST_CASE(
    "the regex format: bad headerAnchor surfaces a compile error (streaming)",
    "[regex_parser][multiline][header_anchor]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<ts>\d{4}-\d{2}-\d{2})\s+(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate bad{
        .name = "test-header-anchor-bad-streaming",
        .regex = {.pattern = pattern, .headerAnchor = R"((?<a)"},
        .continuation = ContinuationMode::UntilNextHeader,
        .sampleLines = {"2026-01-01 INFO ok"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    const loglib::FormatSpec format = RegexSpec(bad.regex, bad.continuation);

    const std::string payload = "2026-01-01 ERROR boom\nTraceback\n2026-01-02 INFO ok\n";
    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("anchor_bad_stream.log"));
    CollectingStreamSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);

    std::vector<LogLine *> lines;
    for (auto &b : sink.batches)
    {
        for (auto &l : b.lines)
        {
            lines.push_back(&l);
        }
    }
    const auto errors = FlattenSinkErrors(sink);
    REQUIRE(errors.size() == 1);
    CHECK(loglib::FormatParseError(errors.front()).contains("Header anchor compile failed"));
    CHECK(lines.empty());
}

TEST_CASE(
    "the regex format: bad headerAnchor surfaces a compile error (static)", "[regex_parser][multiline][header_anchor]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<ts>\d{4}-\d{2}-\d{2})\s+(?<level>\w+)\s+(?<message>.*)$)";
    const RegexTemplate bad{
        .name = "test-header-anchor-bad-static",
        .regex = {.pattern = pattern, .headerAnchor = R"((?<a)"},
        .continuation = ContinuationMode::UntilNextHeader,
        .sampleLines = {"2026-01-01 INFO ok"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };

    std::string fileText = "2026-01-01 ERROR boom\nTraceback\n2026-01-02 INFO ok\n";

    auto source = MemorySource(fileText);
    FileLineSource *sourcePtr = source.get();
    loglib_test::BufferingSink sink(std::move(source));

    ParseFile(*sourcePtr, RegexSpec(bad.regex, bad.continuation), sink, ParserOptions{});

    LogData data = sink.TakeData();
    const std::vector<loglib::ParseError> errors = sink.TakeErrors();
    REQUIRE(errors.size() == 1);
    CHECK(loglib::FormatParseError(errors.front()).contains("Header anchor compile failed"));
    CHECK(data.Lines().empty());
}

TEST_CASE(
    "the regex format: headerAnchor ignored when continuationMode != UntilNextHeader",
    "[regex_parser][multiline][header_anchor]"
)
{
    using namespace loglib;

    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const std::string payload = "error boom\n"
                                "\tat com.example.Foo.bar(Foo.java:42)\n"
                                "\tat com.example.Baz.qux(Baz.java:7)\n"
                                "info recovered\n";

    auto runOnce = [&](const std::string &anchor) {
        const RegexTemplate extra{
            .name = "test-header-anchor-ignored",
            .regex = {.pattern = pattern, .headerAnchor = anchor},
            .continuation = ContinuationMode::Indented,
            .sampleLines = {"info ok"},
            .autoDetect = false,
            .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
            .description = "",
        };

        const loglib::FormatSpec format = RegexSpec(extra.regex, extra.continuation);
        InMemoryBytesProducer producer(payload);
        StreamLineSource source(std::filesystem::path("anchor_ignored.log"));
        CollectingStreamSink sink;
        ParseStream(producer, source, format, sink, ParserOptions{});
        REQUIRE(sink.finished);
        CHECK(FlattenSinkErrors(sink).empty());

        std::vector<std::string> joined;
        for (auto &b : sink.batches)
        {
            for (auto &l : b.lines)
            {
                const auto value = test_common::ValueByName(l, sink.Keys(), "message");
                const auto m = AsStringView(value);
                REQUIRE(m.has_value());
                joined.emplace_back(*m);
            }
        }
        return joined;
    };

    const auto control = runOnce("");
    const auto withAnchor = runOnce(R"(^\d{4}-)");
    CHECK(control == withAnchor);
}

TEST_CASE("Regex format: ValidateHeaderAnchor accepts empty", "[regex_parser][header_anchor]")
{
    CHECK(ValidateHeaderAnchor("").has_value());
}

TEST_CASE("Regex format: ValidateHeaderAnchor rejects patterns that fail to compile", "[regex_parser][header_anchor]")
{
    const auto checked = ValidateHeaderAnchor(R"((?<a)");
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().message.contains("Header anchor compile failed"));
    CHECK(checked.error().offset.has_value());
}

TEST_CASE("Regex format: ValidateHeaderAnchor accepts patterns without named groups", "[regex_parser][header_anchor]")
{
    CHECK(ValidateHeaderAnchor(R"(^\d{4}-)").has_value());
}

TEST_CASE("Regex format: handles empty file cleanly", "[regex_parser]")
{
    // An empty regex file must be refused by `ParseFile(path)`
    // (its `file_size(file) == 0` guard fires before the parser
    // runs). Exercised here so the guard stays wired for the
    // regex path — a future refactor that let empty files reach
    // the regex format::Parse` would crash on the mmap
    // sizing rather than surface a clean error.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write("regex_empty.log", "");
    CHECK_THROWS_AS(ParseFile(filePath), std::runtime_error);
}
