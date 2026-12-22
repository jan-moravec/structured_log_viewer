#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/sources.hpp>
#include <test_common/temp_dir.hpp>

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

/** The template that detection picks for the head of the file, or nullopt. */
std::optional<RegexTemplate> DetectTemplate(const std::filesystem::path &file)
{
    const RegexTemplate *found = RegexTemplateCatalog::Builtin().Detect(ReadProbeHead(file));
    return found != nullptr ? std::optional<RegexTemplate>(*found) : std::nullopt;
}

} // namespace

TEST_CASE("Detection picks a built-in template for two syslog lines", "[regex_parser]")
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

TEST_CASE("Detection rejects a file of one line", "[regex_parser]")
{
    // One matched line is too brittle for auto-detect; the probe requires at least two non-blank lines.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath =
        fileDir.Write("regex_oneline.log", "Apr 28 04:02:03 host-a systemd: System starting\n");
    CHECK_FALSE(DetectTemplate(filePath).has_value());
}

TEST_CASE("Detection does not claim JSON files as regex", "[regex_parser]")
{
    // A file that another probe claims must not be claimed by a regex too.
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
    CHECK(format->format == LogFormat::Json);
}

TEST_CASE("A regex parse with an empty pattern gives one error", "[regex_parser]")
{
    // A parse without a pattern must not crash. It reports one error and ends.
    const FormatSpec format = RegexSpec(RegexSettings{});

    auto result = ParseSource(
        format,
        MemorySource(
            "Apr 28 04:02:03 host-a systemd: System starting\n"
            "Apr 28 04:02:04 host-a systemd: another line\n"
        )
    );
    REQUIRE(result.errors.size() == 1);
    CHECK(FormatParseError(result.errors[0]).contains("non-empty pattern"));
    CHECK(result.data.Lines().empty());
}

TEST_CASE("A pattern that does not compile is an error", "[regex_parser]")
{
    const FormatSpec format = RegexSpec({.pattern = R"((?<a)"}); // dangling group

    auto result = ParseSource(format, MemorySource("anything\nat all\n"));
    REQUIRE(result.errors.size() == 1);
    CHECK(FormatParseError(result.errors[0]).contains("Pattern compile failed"));
    CHECK(result.data.Lines().empty());
}

TEST_CASE("A pattern without named groups is an error", "[regex_parser]")
{
    // Anonymous groups give no columns, so the pattern is refused.
    const FormatSpec format = RegexSpec({.pattern = R"(^(\w+)\s+(.*)$)"});

    auto result = ParseSource(format, MemorySource("a b\nc d\n"));
    REQUIRE(result.errors.size() == 1);
    CHECK(FormatParseError(result.errors[0]).contains("named capture groups"));
    CHECK(result.data.Lines().empty());
}

TEST_CASE("A regex parses matching lines", "[regex_parser]")
{
    // Named groups become columns.
    const FormatSpec format = RegexSpec({.pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)"});

    auto result = ParseSource(format, MemorySource("info hello\nerror boom\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "level")) == std::string_view{"info"});
    CHECK(
        AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "message")) == std::string_view{"hello"}
    );
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "level")) == std::string_view{"error"});
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "message")) == std::string_view{"boom"});
}

TEST_CASE("Numeric captures are typed", "[regex_parser]")
{
    // Captures are typed as bare cells of the other text formats are.
    const FormatSpec format = RegexSpec({.pattern = R"(^(?<level>\w+)\s+(?<code>\d+)\s+(?<ratio>\S+)\s+(?<ok>\S+)$)"});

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
    CHECK(std::get<std::uint64_t>(ValueByName(row0, result.data.Keys(), "code")) == 200U);
    CHECK(std::get<double>(ValueByName(row0, result.data.Keys(), "ratio")) == Catch::Approx(0.75));
    CHECK(std::get<bool>(ValueByName(row0, result.data.Keys(), "ok")) == true);

    const auto &row1 = result.data.Lines()[1];
    CHECK(std::get<std::uint64_t>(ValueByName(row1, result.data.Keys(), "code")) == 404U);
    CHECK(std::get<double>(ValueByName(row1, result.data.Keys(), "ratio")) == Catch::Approx(-1.5));
    CHECK(std::get<bool>(ValueByName(row1, result.data.Keys(), "ok")) == false);
}

TEST_CASE("Lines that do not match are errors", "[regex_parser]")
{
    // Non-match is per-line; the rest of the file still parses.
    const FormatSpec format = RegexSpec({.pattern = R"(^(?<level>\w+):(?<message>.+)$)"});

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
    CHECK(FormatParseError(result.errors[0]).contains("line 2"));
    CHECK(FormatParseError(result.errors[0]).contains("did not match"));
}

TEST_CASE("Invalid UTF-8 is an error for a pattern in UTF mode", "[regex_parser]")
{
    // A leading (*UTF) makes the pattern a UTF pattern. A line that is not valid UTF-8 must give an error for that line
    // and not be read as if it were valid.
    const FormatSpec format = RegexSpec({.pattern = R"((*UTF)^(?<level>\w+):(?<message>.+)$)"});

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
    CHECK(FormatParseError(result.errors[0]).contains("line 2"));
    CHECK(FormatParseError(result.errors[0]).contains("UTF-8"));
}

TEST_CASE("An optional group that did not match gives no value", "[regex_parser]")
{
    // pid is optional and absent from the first line. A group that took no part in the match gives no value, not an
    // empty string.
    const FormatSpec format = RegexSpec({.pattern = R"(^(?<program>\w+)(?:\[(?<pid>\d+)\])?:\s+(?<message>.*)$)"});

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
    CHECK(AsStringView(ValueByName(row0, result.data.Keys(), "program")) == std::string_view{"systemd"});
    CHECK(std::holds_alternative<std::monostate>(ValueByName(row0, result.data.Keys(), "pid")));
    CHECK_FALSE(ToMap(row0, result.data.Keys()).contains("pid"));

    const auto &row1 = result.data.Lines()[1];
    CHECK(AsStringView(ValueByName(row1, result.data.Keys(), "program")) == std::string_view{"configd"});
    CHECK(std::get<std::uint64_t>(ValueByName(row1, result.data.Keys(), "pid")) == 17U);
}

TEST_CASE("Detection picks the template that matches the file", "[regex_parser]")
{
    // The whole detection, the regex templates included, on two syslog lines without a header.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_e2e.log",
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Apr 28 04:02:04 host-b CRON[1234]: (root) CMD (test)\n"
    );

    const auto detected = DetectFormat(ReadProbeHead(filePath));
    REQUIRE(detected.has_value());
    REQUIRE(detected->format == LogFormat::Regex);
    auto result = ParsePath(*detected, filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    // Columns from the syslog template.
    CHECK(
        AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "hostname")) == std::string_view{"host-a"}
    );
    CHECK(
        AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "program")) == std::string_view{"systemd"}
    );
    CHECK(
        AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "hostname")) == std::string_view{"host-b"}
    );
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "program")) == std::string_view{"CRON"});
    CHECK(std::get<std::uint64_t>(ValueByName(result.data.Lines()[1], result.data.Keys(), "pid")) == 1234U);
}

TEST_CASE("Detection does not take JSON or CSV files for a regex", "[regex_parser]")
{
    // JSON is tried before the regex templates, so a JSON file is not claimed by a syslog template.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_precedence.log",
        R"({"level":"info","msg":"hello"})"
        "\n"
        R"({"level":"warn","msg":"world"})"
        "\n"
    );

    const auto detected = DetectFormat(ReadProbeHead(filePath));
    REQUIRE(detected.has_value());
    REQUIRE(detected->format == LogFormat::Json);
    auto result = ParsePath(*detected, filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    // The level column exists only if the file was read as JSON.
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "level")) == std::string_view{"info"});
}

TEST_CASE("Named groups become values", "[regex_parser]")
{
    const FormatSpec format = RegexSpec({.pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)"});

    auto result = ParseSource(format, MemorySource("info hello world\n"));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const auto &line = result.data.Lines()[0];
    CHECK(AsStringView(ValueByName(line, result.data.Keys(), "level")) == std::string_view{"info"});
    CHECK(AsStringView(ValueByName(line, result.data.Keys(), "message")) == std::string_view{"hello world"});
}

TEST_CASE("A byte order mark does not stop detection or parsing", "[regex_parser]")
{
    // Some editors put a byte order mark at the start of a file, which would make the ^ of a template fail on the first
    // line.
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

    const auto detectedFormat = DetectFormat(ReadProbeHead(filePath));
    REQUIRE(detectedFormat.has_value());
    REQUIRE(detectedFormat->format == LogFormat::Regex);
    auto result = ParsePath(*detectedFormat, filePath);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(
        AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "hostname")) == std::string_view{"host-a"}
    );
}

TEST_CASE("Columns appear in the order of the groups in the pattern", "[regex_parser]")
{
    // The regex library lists named groups alphabetically, but columns follow the order in which keys are added, so the
    // groups are added in the order of the pattern.
    const FormatSpec format = RegexSpec({.pattern = R"(^(?<message>[^|]*)\|(?<level>\w+)$)"});

    auto result = ParseSource(format, MemorySource("hello world|info\n"));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);

    const KeyId messageKey = result.data.Keys().Find("message");
    const KeyId levelKey = result.data.Keys().Find("level");
    REQUIRE(messageKey != INVALID_KEY_ID);
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK(messageKey < levelKey);
}

/**
 * The names of the groups are added to the key index before the parse starts. The first batch has to announce them as
 * new keys, or a streamed table has rows without columns.
 */
TEST_CASE("A streamed regex parse announces the columns of the named groups", "[regex_parser]")
{
    using namespace loglib;

    const FormatSpec format = RegexSpec({.pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)"});

    const std::string payload = "info hello\n"
                                "warn world\n"
                                "error boom\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));

    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);
    CHECK_FALSE(sink.cancelled);

    // Both names must be announced by some batch.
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

    // The rows hold the captured values.
    size_t totalLines = 0;
    for (const auto &batch : sink.batches)
    {
        totalLines += batch.lines.size();
    }
    CHECK(totalLines == 3);
}

namespace
{

/**
 * Parses two lines from a stream with the pattern and returns the errors. The text of the lines does not matter,
 * because the errors come before any line is decoded.
 */
std::vector<ParseError> RunStreamingParseCollectingErrors(std::string_view pattern, std::string_view payload)
{
    const FormatSpec format = RegexSpec({.pattern = std::string{pattern}});
    InMemoryBytesProducer producer(std::string{payload});
    StreamLineSource source(std::filesystem::path("regex_stream_error.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});
    REQUIRE(sink.finishedCalls == 1);
    return sink.Errors();
}

} // namespace

TEST_CASE("A streamed regex parse with an empty pattern is an error", "[regex_parser]")
{
    // Without a pattern in the format or in a configuration the parser reports an error before it decodes a line.
    const FormatSpec format = RegexSpec(RegexSettings{});
    InMemoryBytesProducer producer("one\ntwo\n");
    StreamLineSource source(std::filesystem::path("regex_stream_empty_pattern.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);
    CHECK_FALSE(sink.cancelled);
    const auto errors = sink.Errors();
    REQUIRE(errors.size() == 1);
    CHECK(FormatParseError(errors[0]).contains("non-empty pattern"));
}

TEST_CASE("A streamed regex parse with a pattern that does not compile is an error", "[regex_parser]")
{
    // A group that is not closed does not compile, and the message of the compiler reaches the sink.
    const auto errors = RunStreamingParseCollectingErrors(R"((?<a)", "one\ntwo\n");
    REQUIRE(errors.size() == 1);
    CHECK(FormatParseError(errors[0]).contains("Pattern compile failed"));
}

TEST_CASE("A streamed regex parse with only anonymous groups is an error", "[regex_parser]")
{
    // Refused before decoding, or every line would be reported as not matching.
    const auto errors = RunStreamingParseCollectingErrors(R"(^(\w+)\s+(.*)$)", "info hello\nwarn world\n");
    REQUIRE(errors.size() == 1);
    CHECK(FormatParseError(errors[0]).contains("named capture groups"));
}

TEST_CASE("An indented continuation joins the last named group in a stream", "[regex_parser]")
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

    const FormatSpec format = RegexSpec(extra.regex, extra.continuation);

    const std::string payload = "error boom\n"
                                "\tat com.example.Foo.bar(Foo.java:42)\n"
                                "\tat com.example.Baz.qux(Baz.java:7)\n"
                                "info recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);
    CHECK_FALSE(sink.cancelled);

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

TEST_CASE("A blank line before a continuation stays out of the field", "[regex_parser]")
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

    const FormatSpec format = RegexSpec(extra.regex, extra.continuation);

    const std::string payload = "error boom\n"
                                "\n"
                                "\tat com.example.Foo.bar(Foo.java:42)\n"
                                "\n"
                                "info recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);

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

TEST_CASE("UntilNextHeader joins lines that do not match to the last named group", "[regex_parser]")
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

    const FormatSpec format = RegexSpec(extra.regex, extra.continuation);

    const std::string payload = "[ERROR] boom\n"
                                "Traceback (most recent call last):\n"
                                "During handling of the above exception, another exception occurred:\n"
                                "  File \"a.py\", line 7\n"
                                "[INFO] recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);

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

TEST_CASE("A template without a continuation mode reads single lines", "[regex_parser]")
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

    const FormatSpec format = RegexSpec(extra.regex, extra.continuation);

    const std::string payload = "error boom\n"
                                "\tat com.example.Foo.bar(Foo.java:42)\n"
                                "info recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);

    std::vector<LogLine *> lines;
    std::vector<ParseError> errors;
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

TEST_CASE("Indented continuations of a file join the last named group", "[regex_parser]")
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

    const FormatSpec format = RegexSpec(extra.regex, extra.continuation);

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
        UNSCOPED_INFO("parse error: " << FormatParseError(e));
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

TEST_CASE("A continuation line in the next batch joins the open record in a file", "[regex_parser]")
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

    const std::string fileText = "error boom\n"
                                 "\tat com.example.Foo.bar(Foo.java:42)\n"
                                 "\tat com.example.Baz.qux(Baz.java:7)\n"
                                 "\tat com.example.Wibble.wobble(Wibble.java:99)\n"
                                 "info recovered\n";

    auto source = MemorySource(fileText);
    FileLineSource *sourcePtr = source.get();

    auto [data, errors] = ParseSource(RegexSpec(extra.regex, extra.continuation), std::move(source), options);
    for (const auto &e : errors)
    {
        UNSCOPED_INFO("parse error: " << FormatParseError(e));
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

TEST_CASE("A blank line among continuation lines across batches stays in the span", "[regex_parser]")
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

    const std::string fileText = "error boom\n"
                                 "\n"
                                 "\tat com.example.Foo.bar(Foo.java:42)\n"
                                 "info recovered\n";

    auto source = MemorySource(fileText);
    FileLineSource *sourcePtr = source.get();

    auto [data, errors] = ParseSource(RegexSpec(extra.regex, extra.continuation), std::move(source), options);
    for (const auto &e : errors)
    {
        UNSCOPED_INFO("parse error: " << FormatParseError(e));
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

TEST_CASE("Leading blank lines and a new header are not joined to the open record", "[regex_parser]")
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

    const std::string fileText = "error boom\n"
                                 "\n"
                                 "info recovered\n";

    auto source = MemorySource(fileText);
    FileLineSource *sourcePtr = source.get();

    auto [data, errors] = ParseSource(RegexSpec(extra.regex, extra.continuation), std::move(source), options);
    REQUIRE(errors.empty());
    REQUIRE(data.Lines().size() == 2);

    const std::string firstRaw = sourcePtr->RawLine(data.Lines()[0].LineId());
    CHECK(firstRaw == "error boom");
    const std::string secondRaw = sourcePtr->RawLine(data.Lines()[1].LineId());
    CHECK(secondRaw == "info recovered");
}

TEST_CASE("ValidateRegexPattern rejects an empty pattern", "[regex_parser]")
{
    // The application checks a pattern before it starts a stream, and the message must be that of the parser.
    const auto checked = ValidateRegexPattern("");
    REQUIRE_FALSE(checked.has_value());
    CHECK_FALSE(checked.error().offset.has_value());
    CHECK(checked.error().message.contains("non-empty pattern"));
}

TEST_CASE("ValidateRegexPattern rejects a pattern that does not compile", "[regex_parser]")
{
    // The message starts as that of a parse does.
    const auto checked = ValidateRegexPattern(R"((?<a)");
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().offset.has_value());
    CHECK(checked.error().message.contains("Pattern compile failed"));
}

TEST_CASE("ValidateRegexPattern rejects a pattern without named groups", "[regex_parser]")
{
    // The same rule as the parser: without named groups there are no columns.
    const auto checked = ValidateRegexPattern(R"(^(\w+)\s+(.*)$)");
    REQUIRE_FALSE(checked.has_value());
    CHECK_FALSE(checked.error().offset.has_value());
    CHECK(checked.error().message.contains("named capture groups"));
}

TEST_CASE("ValidateRegexPattern accepts valid patterns", "[regex_parser]")
{
    CHECK(ValidateRegexPattern(R"(^(?<level>\w+)\s+(?<message>.*)$)").has_value());
}

TEST_CASE("PatternMatchesLine is false for an empty pattern", "[regex_parser]")
{
    // The editor checks every sample line while the pattern is typed, so an empty pattern must neither crash nor accept
    // the line.
    CHECK_FALSE(PatternMatchesLine("", "any line"));
}

TEST_CASE("PatternMatchesLine is false for a pattern that does not compile", "[regex_parser]")
{
    // The same for a group that is not closed yet.
    CHECK_FALSE(PatternMatchesLine(R"((?<a)", "any line"));
}

TEST_CASE("PatternMatchesLine is true only when the whole line matches", "[regex_parser]")
{
    // A line matches only when a parse would give a row for it, so the pattern has to cover the whole line.
    constexpr std::string_view PATTERN = R"(^USER\s+(?<id>\d+)$)";
    CHECK(PatternMatchesLine(PATTERN, "USER 42"));
    CHECK_FALSE(PatternMatchesLine(PATTERN, "prefix USER 42 suffix"));
    CHECK_FALSE(PatternMatchesLine(PATTERN, "USER not-a-number"));
}

TEST_CASE("Detection finds nothing in a missing file", "[regex_parser]")
{
    // ReadProbeHead gives an empty head for a file that cannot be opened, and detection finds nothing in it.
    const std::filesystem::path missing = std::filesystem::temp_directory_path() / "regex_parser_missing_file_test.log";
    std::filesystem::remove(missing);
    REQUIRE_FALSE(std::filesystem::exists(missing));
    CHECK_FALSE(DetectTemplate(missing).has_value());
}

TEST_CASE("Optional groups that did not match are left empty", "[regex_parser]")
{
    // The first line has no pid and the second one has.
    const FormatSpec format = RegexSpec({.pattern = R"(^(?<program>\w+)(?:\[(?<pid>\d+)\])?:\s+(?<message>.*)$)"});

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
    CHECK(AsStringView(ValueByName(row0, result.data.Keys(), "program")) == std::string_view{"systemd"});
    CHECK(AsStringView(ValueByName(row0, result.data.Keys(), "message")) == std::string_view{"System starting"});
    CHECK(std::holds_alternative<std::monostate>(ValueByName(row0, result.data.Keys(), "pid")));

    const auto &row1 = result.data.Lines()[1];
    CHECK(AsStringView(ValueByName(row1, result.data.Keys(), "program")) == std::string_view{"configd"});
    CHECK(AsStringView(ValueByName(row1, result.data.Keys(), "message")) == std::string_view{"network changed"});
    CHECK_FALSE(std::holds_alternative<std::monostate>(ValueByName(row1, result.data.Keys(), "pid")));
}

TEST_CASE("A header anchor replaces the header probe in a stream", "[regex_parser]")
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

    const FormatSpec format = RegexSpec(anchored.regex, anchored.continuation);

    const std::string payload = "2026-01-01 ERROR boom\n"
                                "Traceback (most recent call last):\n"
                                "  File \"a.py\", line 7\n"
                                "During handling of the above exception, another exception occurred:\n"
                                "2026-01-02 INFO recovered\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("anchor_stream.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);
    CHECK(sink.Errors().empty());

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

TEST_CASE("A header anchor replaces the header probe across batches of a file", "[regex_parser]")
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

    const std::string fileText = "2026-01-01 ERROR boom\n"
                                 "Traceback (most recent call last):\n"
                                 "  File \"a.py\", line 7\n"
                                 "During handling of the above exception, another exception occurred:\n"
                                 "  File \"b.py\", line 9\n"
                                 "2026-01-02 INFO recovered\n";

    auto source = MemorySource(fileText);

    auto [data, errors] = ParseSource(RegexSpec(anchored.regex, anchored.continuation), std::move(source), options);
    for (const auto &e : errors)
    {
        UNSCOPED_INFO("parse error: " << FormatParseError(e));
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

TEST_CASE("A header anchor that does not compile is an error in a stream", "[regex_parser]")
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

    const FormatSpec format = RegexSpec(bad.regex, bad.continuation);

    const std::string payload = "2026-01-01 ERROR boom\nTraceback\n2026-01-02 INFO ok\n";
    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("anchor_bad_stream.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);

    std::vector<LogLine *> lines;
    for (auto &b : sink.batches)
    {
        for (auto &l : b.lines)
        {
            lines.push_back(&l);
        }
    }
    const auto errors = sink.Errors();
    REQUIRE(errors.size() == 1);
    CHECK(FormatParseError(errors.front()).contains("Header anchor compile failed"));
    CHECK(lines.empty());
}

TEST_CASE("A header anchor that does not compile is an error in a file", "[regex_parser]")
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

    const std::string fileText = "2026-01-01 ERROR boom\nTraceback\n2026-01-02 INFO ok\n";

    auto source = MemorySource(fileText);

    auto [data, errors] = ParseSource(RegexSpec(bad.regex, bad.continuation), std::move(source));
    REQUIRE(errors.size() == 1);
    CHECK(FormatParseError(errors.front()).contains("Header anchor compile failed"));
    CHECK(data.Lines().empty());
}

TEST_CASE("The header anchor is ignored without UntilNextHeader", "[regex_parser]")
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

        const FormatSpec format = RegexSpec(extra.regex, extra.continuation);
        InMemoryBytesProducer producer(payload);
        StreamLineSource source(std::filesystem::path("anchor_ignored.log"));
        CollectingSink sink;
        ParseStream(producer, source, format, sink, ParserOptions{});
        REQUIRE(sink.finishedCalls == 1);
        CHECK(sink.Errors().empty());

        std::vector<std::string> joined;
        for (auto &b : sink.batches)
        {
            for (auto &l : b.lines)
            {
                const auto value = ValueByName(l, sink.Keys(), "message");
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

TEST_CASE("ValidateHeaderAnchor accepts an empty anchor", "[regex_parser]")
{
    CHECK(ValidateHeaderAnchor("").has_value());
}

TEST_CASE("ValidateHeaderAnchor rejects a pattern that does not compile", "[regex_parser]")
{
    const auto checked = ValidateHeaderAnchor(R"((?<a)");
    REQUIRE_FALSE(checked.has_value());
    CHECK(checked.error().message.contains("Header anchor compile failed"));
    CHECK(checked.error().offset.has_value());
}

TEST_CASE("ValidateHeaderAnchor accepts a pattern without named groups", "[regex_parser]")
{
    CHECK(ValidateHeaderAnchor(R"(^\d{4}-)").has_value());
}

TEST_CASE("A saved regex source restores its multi-line parse without the template", "[regex_parser]")
{
    // The pattern is deliberately not in any template registry.
    const std::string pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    const std::string payload = "error boom\n"
                                "\tat Foo.bar\n"
                                "\tat Baz.qux\n"
                                "info recovered\n";

    SourceDescriptor saved;
    saved.kind = SourceDescriptor::Kind::NetworkStream;
    saved.format.format = LogFormat::Regex;
    saved.locators = {{.path = "tcp://example", .key = "tcp://example"}};
    saved.format.regex.pattern = pattern;
    saved.format.continuation = ContinuationMode::Indented;

    LogConfiguration configuration;
    configuration.source = saved;
    const test_common::TempDir configFileDir("configfile");
    const std::filesystem::path configFilePath = configFileDir.Write("explicit_time_source.json", "");
    SaveConfiguration(configuration, configFilePath, SaveScope::Full);

    const LogConfiguration loaded = LoadConfiguration(configFilePath);
    REQUIRE(loaded.source.has_value());
    const SourceDescriptor &restored = *loaded.source;
    CHECK(restored.format.continuation == ContinuationMode::Indented);
    CHECK(restored.format.regex.headerAnchor.empty());
    CHECK(RegexTemplateCatalog::Builtin().FindByPattern(restored.format.regex.pattern) == nullptr);

    const FormatSpec format = RegexSpec(restored.format.regex, restored.format.continuation);
    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("regex.log"));
    CollectingSink sink;
    ParseStream(producer, source, format, sink, ParserOptions{});
    REQUIRE(sink.finishedCalls == 1);
    CHECK(sink.Errors().empty());
    CHECK(sink.Lines().size() == 2);
}

TEST_CASE("A line that needs too much backtracking is an error and the next line parses", "[regex_parser]")
{
    const std::string text = std::string(40, 'a') + "!b\naab\n";

    auto result = ParseSource(RegexSpec({.pattern = "^(?<m>(a+)+)b$"}), MemorySource(text));

    REQUIRE(result.errors.size() == 1);
    CHECK(FormatParseError(result.errors[0]).contains("backtracking limit"));
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "m")) == std::string_view{"aa"});
}
