#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/sources.hpp>
#include <test_common/temp_dir.hpp>

#include <loglib/core/log_data.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/internal/embedded_regex_templates.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/regex_pattern_checks.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** A file name for a template, whose name may hold a slash and other punctuation. */
std::string SlugifyName(std::string_view name)
{
    std::string slug{name};
    std::ranges::replace_if(
        slug, [](char c) { return !static_cast<bool>(std::isalnum(static_cast<unsigned char>(c))); }, '_'
    );
    return slug;
}

/** Parses a file of the lines with the pattern. */
ParseResult ParseLinesWith(std::string_view pattern, std::span<const std::string> lines, std::string_view filePath)
{
    std::string content;
    for (const std::string &line : lines)
    {
        content.append(line);
        content.push_back('\n');
    }
    const FormatSpec format = RegexSpec({.pattern = std::string(pattern)});
    return ParseSource(format, MemorySource(std::move(content), filePath));
}

/** The template that detection picks for the head of the file, or nullopt. */
std::optional<RegexTemplate> DetectTemplate(
    const std::filesystem::path &file, const RegexTemplateCatalog &catalog = RegexTemplateCatalog::Builtin()
)
{
    const RegexTemplate *found = catalog.Detect(ReadProbeHead(file));
    return found != nullptr ? std::optional<RegexTemplate>(*found) : std::nullopt;
}

/** The template that detection picks for the sample, or nullopt. */
std::optional<RegexTemplate> DetectTemplateIn(
    std::string_view sample, const RegexTemplateCatalog &catalog = RegexTemplateCatalog::Builtin()
)
{
    const RegexTemplate *found = catalog.Detect(sample);
    return found != nullptr ? std::optional<RegexTemplate>(*found) : std::nullopt;
}

/** A catalog with the extras after the built-in templates. */
RegexTemplateCatalog CatalogWith(std::vector<RegexTemplate> extras)
{
    return RegexTemplateCatalog::Builtin().WithExtras(std::move(extras));
}

} // namespace

TEST_CASE("Built-in regex templates compile and parse their sample lines", "[regex_templates]")
{
    // Every sample line of every built-in template has to give one row, which also shows that the patterns compile.
    const auto builtins = RegexTemplateCatalog::Builtin().Builtins();
    REQUIRE_FALSE(builtins.empty());

    for (const RegexTemplate &t : builtins)
    {
        INFO("template: " << t.name);
        REQUIRE_FALSE(t.sampleLines.empty());

        // Detection needs two lines, so the pattern is given directly and a template with one sample parses too.
        const ParseResult result = ParseLinesWith(
            t.regex.pattern,
            std::span<const std::string>(t.sampleLines),
            "regex_templates_" + SlugifyName(t.name) + ".log"
        );
        CHECK(result.errors.empty());
        CHECK(result.data.Lines().size() == t.sampleLines.size());
    }
}

TEST_CASE("Detect identifies syslog samples", "[regex_templates]")
{
    // The syslog samples must not be claimed by another template. The first template in the order of the probe wins.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_templates_detect.log",
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Jun 27 01:47:20 host-b configd[17]: network changed\n"
    );
    const auto detected = DetectTemplate(filePath);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");
}

TEST_CASE("Detect identifies Apache CLF samples", "[regex_templates]")
{
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_templates_detect_clf.log",
        R"(127.0.0.1 - frank [10/Oct/2000:13:55:36 -0700] "GET /apache_pb.gif HTTP/1.0" 200 2326)"
        "\n"
        R"(10.1.10.51 - - [23/Dec/2014:21:20:35 +0000] "POST /api/1/rest/foo HTTP/1.1" 200 -)"
        "\n"
    );
    const auto detected = DetectTemplate(filePath);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Apache/nginx Common Log Format");
}

TEST_CASE("Detect identifies every built-in template's sample lines", "[regex_templates]")
{
    const auto builtins = RegexTemplateCatalog::Builtin().Builtins();
    REQUIRE_FALSE(builtins.empty());

    for (const RegexTemplate &t : builtins)
    {
        INFO("template: " << t.name);
        REQUIRE(t.sampleLines.size() >= 2); // IS_VALID_MIN_MATCHES

        std::string sniff;
        for (const std::string &line : t.sampleLines)
        {
            sniff.append(line);
            sniff.push_back('\n');
        }

        const auto detected = DetectTemplateIn(sniff);
        REQUIRE(detected.has_value());

        CHECK(detected->name == t.name);

        const ParseResult result = ParseLinesWith(
            detected->regex.pattern,
            std::span<const std::string>(t.sampleLines),
            "regex_templates_sweep_" + SlugifyName(t.name) + ".log"
        );
        CHECK(result.errors.empty());
        CHECK(result.data.Lines().size() == t.sampleLines.size());
    }
}

TEST_CASE("Java lines with ISO timestamps are not taken for Zap lines", "[regex_templates]")
{
    const auto dashed = DetectTemplateIn(
        "2024-04-28T04:02:03.123Z INFO  [main] com.example.App - Application starting\n"
        "2024-04-28T04:02:04.456Z WARN [http-nio-8080-exec-1] App - Slow request\n"
    );
    REQUIRE(dashed.has_value());
    CHECK(dashed->name == "Java / log4j / SLF4J Logback");

    const auto withColon = DetectTemplateIn(
        "2024-04-28T04:02:03.123Z INFO [main] com.example.App: Application starting\n"
        "2024-04-28T04:02:04.456Z ERROR [main] com.example.Worker$Inner: Task failed\n"
    );
    REQUIRE(withColon.has_value());
    CHECK(withColon->name == "Java / log4j / SLF4J Logback");
}

TEST_CASE("Java lines with ISO timestamps and no thread are detected by their logger", "[regex_templates]")
{
    const auto dashed = DetectTemplateIn(
        "2024-04-28T04:02:03.123Z INFO com.example.App - Application starting\n"
        "2024-04-28T04:02:04.456Z WARN com.example.App - Slow request\n"
    );
    REQUIRE(dashed.has_value());
    CHECK(dashed->name == "Java / log4j / SLF4J Logback");

    // The syslog template would read the level as the host name.
    const auto withColon = DetectTemplateIn(
        "2024-04-28T04:02:03.123Z INFO com.example.App: Application starting\n"
        "2024-04-28T04:02:04.456Z ERROR com.example.Worker$Inner: Task failed\n"
    );
    REQUIRE(withColon.has_value());
    CHECK(withColon->name == "Java / log4j / SLF4J Logback");

    const auto withSpacedColon = DetectTemplateIn(
        "2024-04-28T04:02:03.123Z INFO  com.example.App : Application starting\n"
        "2024-04-28T04:02:04.456Z ERROR com.example.Worker$Inner : Task failed\n"
    );
    REQUIRE(withSpacedColon.has_value());
    CHECK(withSpacedColon->name == "Java / log4j / SLF4J Logback");
}

TEST_CASE("Zap messages may start with a dotted name that is not a Java logger", "[regex_templates]")
{
    const std::vector<std::string> samples{
        "2024-04-28T04:02:03.123Z ERROR net.Dial: connection refused\n"
        "2024-04-28T04:02:04.456Z ERROR http.Server: closed\n",
        "2024-04-28T04:02:03.123Z ERROR api.example.com: certificate expired\n"
        "2024-04-28T04:02:04.456Z WARN db.example.com: slow response\n",
        "2024-04-28T04:02:03.123Z ERROR 10.0.0.5: connection refused\n"
        "2024-04-28T04:02:04.456Z WARN 10.0.0.7 - request timed out\n",
    };
    for (const std::string &sample : samples)
    {
        INFO("sample: " << sample);
        const auto detected = DetectTemplateIn(sample);
        REQUIRE(detected.has_value());
        CHECK(detected->name == "Uber Zap (console)");
    }
}

TEST_CASE("Zap messages may start with a bracketed word", "[regex_templates]")
{
    const auto detected = DetectTemplateIn(
        "2024-04-28T04:02:03.123Z INFO [core] Channel created\n"
        "2024-04-28T04:02:04.456Z ERROR [transport] error: connection reset\n"
        "2024-04-28T04:02:05.456Z WARN main.go:42 [main] com.example.App - quoted text\n"
    );
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Uber Zap (console)");

    const std::vector<std::string> lines{
        "2024-04-28T04:02:04.456Z ERROR [transport] error: connection reset",
        "2024-04-28T04:02:05.456Z WARN main.go:42 [main] com.example.App - quoted text",
    };
    const ParseResult result =
        ParseLinesWith(detected->regex.pattern, std::span<const std::string>(lines), "zap_bracketed_message.log");
    CHECK(result.errors.empty());
    CHECK(result.data.Lines().size() == lines.size());
}

TEST_CASE("A line in the Java style keeps its own row in a file read as Zap", "[regex_templates]")
{
    // Such a line does not count when Zap is detected. It must still start a record, because the Zap template joins
    // every line that is not a header to the row before it.
    const std::vector<std::string> samples{
        // The gRPC library logs through Zap with a component and a dotted prefix.
        "2024-04-28T04:02:03.123Z INFO main.go:42 server started\n"
        "2024-04-28T04:02:04.123Z INFO [core] Channel created\n"
        "2024-04-28T04:02:05.123Z ERROR [balancer] base.baseBalancer: got new state\n",
        // A Java log whose first lines name no thread looks the same as Zap.
        "2024-04-28T04:02:03.123Z INFO Starting up\n"
        "2024-04-28T04:02:04.123Z INFO Reading configuration\n"
        "2024-04-28T04:02:05.123Z ERROR [main] com.example.Worker - Task failed\n",
    };
    const std::vector<std::string> lastMessages{
        "[balancer] base.baseBalancer: got new state",
        "[main] com.example.Worker - Task failed",
    };

    for (std::size_t i = 0; i < samples.size(); ++i)
    {
        INFO("sample: " << samples[i]);
        const auto detected = DetectTemplateIn(samples[i]);
        REQUIRE(detected.has_value());
        CHECK(detected->name == "Uber Zap (console)");

        const FormatSpec format = RegexSpec(detected->regex, detected->continuation);
        const ParseResult result = ParseSource(format, MemorySource(samples[i], "zap_java_style.log"));
        CHECK(result.errors.empty());
        REQUIRE(result.data.Lines().size() == 3);
        const auto level = ValueByName(result.data.Lines()[2], result.data.Keys(), "level");
        const auto message = ValueByName(result.data.Lines()[2], result.data.Keys(), "message");
        REQUIRE(std::holds_alternative<std::string_view>(level));
        CHECK(std::get<std::string_view>(level) == "ERROR");
        REQUIRE(std::holds_alternative<std::string_view>(message));
        CHECK(std::get<std::string_view>(message) == lastMessages[i]);
    }
}

TEST_CASE("A spdlog line with a logger name is detected as spdlog", "[regex_templates]")
{
    const auto detected = DetectTemplateIn(
        "[2024-04-28 04:02:03.123] [trader] [info] Order accepted\n"
        "[2024-04-28 04:02:04.456] [trader] [error] Order rejected\n"
    );
    REQUIRE(detected.has_value());
    CHECK(detected->name == "spdlog");
}

TEST_CASE("FindByPattern round-trips every built-in entry", "[regex_templates]")
{
    // The application finds the name of a template again from a saved pattern.
    for (const RegexTemplate &t : RegexTemplateCatalog::Builtin().Builtins())
    {
        INFO("template: " << t.name);
        const RegexTemplate *found = RegexTemplateCatalog::Builtin().FindByPattern(t.regex.pattern);
        REQUIRE(found != nullptr);
        CHECK(found->name == t.name);
    }

    // Unknown pattern (user-supplied custom) returns null.
    CHECK(RegexTemplateCatalog::Builtin().FindByPattern("definitely not a built-in pattern") == nullptr);
}

TEST_CASE("Built-in regex templates are returned in priority-then-document order", "[regex_templates]")
{
    // Templates are tried in the order of their priority, so the order of the Apache templates and of the general one
    // is fixed: Combined, Common, Apache error and then Generic.
    const auto builtins = RegexTemplateCatalog::Builtin().Builtins();
    auto indexOf = [&](std::string_view name) -> size_t {
        for (size_t i = 0; i < builtins.size(); ++i)
        {
            if (builtins[i].name == name)
            {
                return i;
            }
        }
        return std::numeric_limits<size_t>::max();
    };

    const size_t combined = indexOf("Apache/nginx Combined Log Format");
    const size_t common = indexOf("Apache/nginx Common Log Format");
    const size_t apacheError = indexOf("Apache error log");
    const size_t generic = indexOf("Generic bracketed level");

    REQUIRE(combined != std::numeric_limits<size_t>::max());
    REQUIRE(common != std::numeric_limits<size_t>::max());
    REQUIRE(apacheError != std::numeric_limits<size_t>::max());
    REQUIRE(generic != std::numeric_limits<size_t>::max());

    INFO(
        "Combined slot=" << combined << ", Common slot=" << common << ", Apache err slot=" << apacheError
                         << ", Generic slot=" << generic
    );
    CHECK(combined < common);
    CHECK(common <= apacheError);
    CHECK(apacheError < generic);

    // A built-in template needs a priority below that of user templates, which is the default.
    for (const RegexTemplate &t : builtins)
    {
        INFO("template: " << t.name);
        CHECK(t.priority < USER_TEMPLATE_DEFAULT_PRIORITY);
    }
}

TEST_CASE("Templates without auto-detection are left out of the probe", "[regex_templates]")
{
    // A user template that matches everything and would be tried first, but has auto-detection off. The built-in
    // template must still be picked.
    const RegexTemplate hiddenCatchAll{
        .name = "Hidden catch-all",
        .regex = {.pattern = R"(^(?<line>.*)$)"},
        .sampleLines = {"any line"},
        .autoDetect = false,
        .priority = 1,
        .description = "",
    };
    const RegexTemplateCatalog catalog = CatalogWith({hiddenCatchAll});

    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_templates_autodetect_off.log",
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Jun 27 01:47:20 host-b configd[17]: network changed\n"
    );
    const auto detected = DetectTemplate(filePath, catalog);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");
}

TEST_CASE("User-registered templates with autoDetect=true participate in the probe", "[regex_templates]")
{
    // With auto-detection on, the same priority does beat the built-in template.
    const RegexTemplate userTemplate{
        .name = "User priority test",
        .regex = {.pattern = R"(^FOO\s+(?<id>\d+)\s+(?<msg>.*)$)"},
        .sampleLines = {"FOO 1 hello"},
        .autoDetect = true,
        .priority = 5,
        .description = "",
    };
    const RegexTemplateCatalog catalog = CatalogWith({userTemplate});

    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_templates_user_priority.log",
        "FOO 1 hello\n"
        "FOO 2 world\n"
    );
    const auto detected = DetectTemplate(filePath, catalog);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "User priority test");
}

TEST_CASE("FindByPattern round-trips built-in and user templates", "[regex_templates]")
{
    // A saved session holds the pattern, and the name is found again from it, among the built-in templates and the user
    // ones.
    for (const RegexTemplate &t : RegexTemplateCatalog::Builtin().Builtins())
    {
        INFO("built-in template: " << t.name);
        const RegexTemplate *found = RegexTemplateCatalog::Builtin().FindByPattern(t.regex.pattern);
        REQUIRE(found != nullptr);
        CHECK(found->name == t.name);
    }

    const RegexTemplate userTemplateA{
        .name = "FindByPattern-A",
        .regex = {.pattern = R"(^ALPHA\s+(?<v>\d+)$)"},
        .sampleLines = {"ALPHA 1"},
        .autoDetect = false,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };
    const RegexTemplate userTemplateB{
        .name = "FindByPattern-B",
        .regex = {.pattern = R"(^BETA\s+(?<v>\w+)$)"},
        .sampleLines = {"BETA hello"},
        .autoDetect = true,
        .priority = USER_TEMPLATE_DEFAULT_PRIORITY,
        .description = "",
    };
    const RegexTemplateCatalog catalog = CatalogWith({userTemplateA, userTemplateB});

    const RegexTemplate *foundA = catalog.FindByPattern(userTemplateA.regex.pattern);
    REQUIRE(foundA != nullptr);
    CHECK(foundA->name == userTemplateA.name);
    const RegexTemplate *foundB = catalog.FindByPattern(userTemplateB.regex.pattern);
    REQUIRE(foundB != nullptr);
    CHECK(foundB->name == userTemplateB.name);

    CHECK(catalog.FindByPattern("definitely not a built-in or user pattern") == nullptr);
}

TEST_CASE("Every shipped JSON declares a description", "[regex_templates]")
{
    // Every built-in template says where its pattern comes from.
    for (const RegexTemplate &t : RegexTemplateCatalog::Builtin().Builtins())
    {
        INFO("template: " << t.name);
        CHECK_FALSE(t.description.empty());
    }
}

TEST_CASE("Built-ins probe before user templates regardless of priority", "[regex_templates]")
{
    // The built-in templates are tried before the user ones, whatever their priorities. The user template matches every
    // line and would win if only the priority counted.
    const RegexTemplate userCatchAll{
        .name = "User catch-all with low priority",
        .regex = {.pattern = R"(^.*$)"},
        .sampleLines = {"any line"},
        .autoDetect = true,
        .priority = 1,
        .description = "",
    };
    const RegexTemplateCatalog catalog = CatalogWith({userCatchAll});

    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_templates_builtins_first.log",
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Jun 27 01:47:20 host-b configd[17]: network changed\n"
    );
    const auto detected = DetectTemplate(filePath, catalog);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");
}

TEST_CASE("Unanchored user templates cannot substring-match the probe", "[regex_templates]")
{
    // A pattern has to match the whole line. Without that, a user pattern without ^ and $ would claim any file that
    // mentions its words.
    const RegexTemplate userUnanchored{
        .name = "User unanchored substring",
        .regex = {.pattern = R"(USER\s+(?<id>\d+))"},
        .sampleLines = {"USER 42"},
        .autoDetect = true,
        .priority = 1,
        .description = "",
    };
    const RegexTemplateCatalog catalog = CatalogWith({userUnanchored});

    // The lines mention USER 42 in the middle, so only a pattern that may match a part of a line would claim them.
    const test_common::TempDir fileDir("file");
    const std::filesystem::path filePath = fileDir.Write(
        "regex_templates_unanchored_user.log",
        "Apr 28 04:02:03 host-a systemd: connect USER 42 ok\n"
        "Jun 27 01:47:20 host-b configd[17]: reload USER 42 done\n"
    );
    const auto detected = DetectTemplate(filePath, catalog);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");
}

TEST_CASE("Java template captures logger separately from message for colon-fused lines", "[regex_templates]")
{
    // The Java template has to take both "logger - message" and "logger: message", or the logger ends up in the message
    // while a row is still given. The pattern is looked up by name, so that a renamed template fails here.
    std::string javaPattern;
    for (const RegexTemplate &t : RegexTemplateCatalog::Builtin().Builtins())
    {
        if (t.name == "Java / log4j / SLF4J Logback")
        {
            javaPattern = t.regex.pattern;
            break;
        }
    }
    REQUIRE_FALSE(javaPattern.empty());
    const FormatSpec format = RegexSpec({.pattern = javaPattern});

    const std::string fileText =
        "2024-04-28 04:02:05.789 ERROR [pool-1-thread-3] com.example.Worker$Inner: Task failed after 3 retries\n"
        "2024-04-28 04:02:06.123 INFO  [main] com.example.App - Application starting\n";

    const ParseResult result = ParseSource(format, MemorySource(fileText));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    // The first row has the colon against the logger. The logger is the class name and the message holds the text only.
    const auto row0logger = ValueByName(result.data.Lines()[0], result.data.Keys(), "logger");
    const auto row0message = ValueByName(result.data.Lines()[0], result.data.Keys(), "message");
    REQUIRE(std::holds_alternative<std::string_view>(row0logger));
    CHECK(std::get<std::string_view>(row0logger) == std::string_view{"com.example.Worker$Inner"});
    REQUIRE(std::holds_alternative<std::string_view>(row0message));
    CHECK(std::get<std::string_view>(row0message) == std::string_view{"Task failed after 3 retries"});

    // The second row has the dash between spaces.
    const auto row1logger = ValueByName(result.data.Lines()[1], result.data.Keys(), "logger");
    const auto row1message = ValueByName(result.data.Lines()[1], result.data.Keys(), "message");
    REQUIRE(std::holds_alternative<std::string_view>(row1logger));
    CHECK(std::get<std::string_view>(row1logger) == std::string_view{"com.example.App"});
    REQUIRE(std::holds_alternative<std::string_view>(row1message));
    CHECK(std::get<std::string_view>(row1message) == std::string_view{"Application starting"});
}

TEST_CASE("Apache error log splits module:level into module and level", "[regex_templates]")
{
    // Apache 2.4 writes the module and the level in one tag, and the level column can only resolve a bare level.
    const RegexTemplate *tmpl = FindTemplateByName("Apache error log");
    REQUIRE(tmpl != nullptr);
    const FormatSpec format = RegexSpec(tmpl->regex, tmpl->continuation);

    const std::string fileText =
        "[Sun Mar 01 00:00:00.017 2026] [authz_core:error] [pid 29982] [client 198.51.100.9:43994] AH01630: denied\n"
        "[Wed Oct 11 14:32:52 2000] [error] [client 127.0.0.1] File does not exist: /var/www/html/foo\n";

    const ParseResult result = ParseSource(format, MemorySource(fileText));
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto row0module = ValueByName(result.data.Lines()[0], result.data.Keys(), "module");
    const auto row0level = ValueByName(result.data.Lines()[0], result.data.Keys(), "level");
    const auto row0client = ValueByName(result.data.Lines()[0], result.data.Keys(), "client");
    REQUIRE(std::holds_alternative<std::string_view>(row0module));
    CHECK(std::get<std::string_view>(row0module) == std::string_view{"authz_core"});
    REQUIRE(std::holds_alternative<std::string_view>(row0level));
    CHECK(std::get<std::string_view>(row0level) == std::string_view{"error"});
    REQUIRE(std::holds_alternative<std::string_view>(row0client));
    CHECK(std::get<std::string_view>(row0client) == std::string_view{"198.51.100.9:43994"});

    // The older form has no module, so the whole tag is the level.
    const auto row1module = ValueByName(result.data.Lines()[1], result.data.Keys(), "module");
    const auto row1level = ValueByName(result.data.Lines()[1], result.data.Keys(), "level");
    CHECK_FALSE(std::holds_alternative<std::string_view>(row1module));
    REQUIRE(std::holds_alternative<std::string_view>(row1level));
    CHECK(std::get<std::string_view>(row1level) == std::string_view{"error"});
}

TEST_CASE("Apache access logs leave a '-' byte count empty", "[regex_templates]")
{
    // A - means that there is no body. Taken as text it would make the column of byte counts mixed.
    for (const std::string_view name : {"Apache/nginx Combined Log Format", "Apache/nginx Common Log Format"})
    {
        CAPTURE(name);
        const RegexTemplate *tmpl = FindTemplateByName(name);
        REQUIRE(tmpl != nullptr);
        const FormatSpec format = RegexSpec(tmpl->regex, tmpl->continuation);

        const std::string tail = name.contains("Combined") ? R"( "-" "curl/8.5.0")" : "";
        std::string content = R"(10.0.0.1 - - [11/Feb/2013:06:43:36 +0000] "GET /a HTTP/1.1" 200 5778)";
        content.append(tail).append("\n");
        content.append(R"(10.0.0.1 - - [11/Feb/2013:06:43:37 +0000] "HEAD /a HTTP/1.1" 304 -)");
        content.append(tail).append("\n");
        const std::string fileText = content;

        const ParseResult result = ParseSource(format, MemorySource(fileText));
        REQUIRE(result.errors.empty());
        REQUIRE(result.data.Lines().size() == 2);
        CHECK_FALSE(
            std::holds_alternative<std::monostate>(ValueByName(result.data.Lines()[0], result.data.Keys(), "bytes"))
        );
        CHECK(std::holds_alternative<std::monostate>(ValueByName(result.data.Lines()[1], result.data.Keys(), "bytes")));
    }
}

namespace
{

struct MultilineCase
{
    std::string_view templateName;
    ContinuationMode expectedMode;
    std::string_view header;
    std::vector<std::string_view> continuationLines;
    std::string_view nextHeader;
    std::string_view lastField;
    std::vector<std::string_view> expectedContainsInLastField;
};

const RegexTemplate &LookupBuiltin(std::string_view name)
{
    for (const RegexTemplate &t : RegexTemplateCatalog::Builtin().Builtins())
    {
        if (t.name == name)
        {
            return t;
        }
    }
    FAIL("Unknown built-in regex template: " << name);
    static const RegexTemplate UNREACHABLE_SENTINEL{};
    return UNREACHABLE_SENTINEL;
}

void ExpectMultilineTemplateFolds(const MultilineCase &tc)
{
    INFO("template: " << tc.templateName);

    const RegexTemplate &t = LookupBuiltin(tc.templateName);
    CHECK(t.continuation == tc.expectedMode);

    std::string content;
    content.append(tc.header);
    content.push_back('\n');
    for (const std::string_view line : tc.continuationLines)
    {
        content.append(line);
        content.push_back('\n');
    }
    content.append(tc.nextHeader);
    content.push_back('\n');

    const std::string fileText = content;

    const FormatSpec format = RegexSpec(t.regex, t.continuation);
    const ParseResult result = ParseSource(format, MemorySource(fileText));

    for (const auto &e : result.errors)
    {
        UNSCOPED_INFO("parse error: " << FormatParseError(e));
    }
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    // Keep LogValue alive while its string_view is used.
    const LogValue joined = ValueByName(result.data.Lines()[0], result.data.Keys(), tc.lastField);
    const auto joinedView = AsStringView(joined);
    REQUIRE(joinedView.has_value());
    for (const std::string_view needle : tc.expectedContainsInLastField)
    {
        UNSCOPED_INFO("expected fragment: " << needle);
        UNSCOPED_INFO("joined value:       " << *joinedView);
        CHECK(joinedView->contains(needle));
    }
}

} // namespace

TEST_CASE("Shipped indented-continuation templates fold indented follow-up lines", "[regex_templates]")
{
    const MultilineCase cases[] = {
        MultilineCase{
            .templateName = "spdlog",
            .expectedMode = ContinuationMode::Indented,
            .header = "[2024-04-28 04:02:03.123] [error] Uncaught exception: bad_alloc",
            .continuationLines =
                {
                    "\tat foo/service.cpp:42",
                    "\tat foo/main.cpp:99",
                },
            .nextHeader = "[2024-04-28 04:02:03.500] [info] recovered",
            .lastField = "message",
            .expectedContainsInLastField = {"bad_alloc", "foo/service.cpp:42", "foo/main.cpp:99"},
        },
        MultilineCase{
            .templateName = "PostgreSQL",
            .expectedMode = ContinuationMode::Indented,
            .header = "2024-04-28 04:02:03.123 UTC [12345] ERROR:  syntax error at or near \"FOOBAR\"",
            .continuationLines =
                {
                    "\tSELECT * FROM",
                    "\t  users",
                    "\t  WHERE id = 1",
                },
            .nextHeader = "2024-04-28 04:02:03.500 UTC [12345] LOG:  statement ended",
            .lastField = "message",
            .expectedContainsInLastField = {"FOOBAR", "SELECT * FROM", "WHERE id = 1"},
        },
        MultilineCase{
            .templateName = "MySQL / MariaDB error log",
            .expectedMode = ContinuationMode::Indented,
            .header = "2024-04-28T04:02:03.123456Z 0 [ERROR] InnoDB: Assertion failure at buf0buf.cc:3141",
            .continuationLines =
                {
                    "\tInnoDB: We intentionally generate a memory trap.",
                    "\tInnoDB: Submit a detailed bug report to https://bugs.mysql.com.",
                },
            .nextHeader = "2024-04-28T04:02:03.999999Z 0 [Note] mysqld: shutting down",
            .lastField = "message",
            .expectedContainsInLastField = {"Assertion failure", "memory trap", "bugs.mysql.com"},
        },
        MultilineCase{
            .templateName = "MongoDB 3.x text log",
            .expectedMode = ContinuationMode::Indented,
            .header = "2024-04-28T04:02:03.123+0000 F QUERY    [conn42] Assertion failed",
            .continuationLines =
                {
                    "\tat src/mongo/db/query/query_planner.cpp:100",
                    "\tat src/mongo/db/exec/plan_stage.cpp:250",
                },
            .nextHeader = "2024-04-28T04:02:03.500+0000 I NETWORK  [conn42] connection closed",
            .lastField = "message",
            .expectedContainsInLastField = {"Assertion failed", "query_planner.cpp:100", "plan_stage.cpp:250"},
        },
        MultilineCase{
            .templateName = "Apache error log",
            .expectedMode = ContinuationMode::Indented,
            .header =
                "[Tue Apr 19 16:38:38.290122 2011] [php:error] [pid 1234] [client 127.0.0.1:50318] PHP Fatal error: "
                "Uncaught Exception",
            .continuationLines =
                {
                    "\tStack trace:",
                    "\t#0 /var/www/html/index.php(10): example()",
                    "\t#1 {main} thrown in /var/www/html/index.php on line 10",
                },
            .nextHeader = "[Tue Apr 19 16:38:39.000000 2011] [core:notice] [pid 9999] AH00094: Command line: 'httpd'",
            .lastField = "message",
            .expectedContainsInLastField = {"Uncaught Exception", "Stack trace:", "index.php(10)", "on line 10"},
        },
        MultilineCase{
            .templateName = "Generic bracketed level",
            .expectedMode = ContinuationMode::Indented,
            .header = "[ERROR] 2024-01-01T00:00:00.000 main Fatal error: NullPointerException",
            .continuationLines =
                {
                    "\tat com.example.A.foo(A.java:10)",
                    "\tat com.example.B.bar(B.java:20)",
                },
            .nextHeader = "[INFO] 2024-01-01T00:00:01.000 main Recovered",
            .lastField = "Message",
            .expectedContainsInLastField = {"NullPointerException", "A.java:10", "B.java:20"},
        },
    };

    for (const MultilineCase &tc : cases)
    {
        ExpectMultilineTemplateFolds(tc);
    }
}

TEST_CASE("Shipped until-next-header templates fold mixed-indent continuation lines", "[regex_templates]")
{
    const MultilineCase cases[] = {
        MultilineCase{
            .templateName = "Uber Zap (console)",
            .expectedMode = ContinuationMode::UntilNextHeader,
            .header = "2024-04-28T04:02:03.123Z ERROR main.go:42 request failed",
            .continuationLines =
                {
                    "goroutine 1 [running]:",
                    "main.main()",
                    "\t/app/main.go:10 +0x1a",
                },
            .nextHeader = "2024-04-28T04:02:03.500Z INFO main.go:99 recovered",
            .lastField = "message",
            .expectedContainsInLastField =
                {"request failed", "goroutine 1 [running]", "main.main()", "/app/main.go:10"},
        },
        MultilineCase{
            .templateName = "Google glog",
            .expectedMode = ContinuationMode::UntilNextHeader,
            .header = "F0701 06:00:00.000000  9999 fatal.cc:42] Process aborted",
            .continuationLines =
                {
                    "*** Check failure stack trace: ***",
                    "    @     0x7fabcdef1234 google::LogMessage::Fail()",
                    "    @     0x7fabcdef2345 google::LogMessage::SendToLog()",
                },
            .nextHeader = "I0701 06:00:00.500000  9999 main.cc:1] restarted",
            .lastField = "message",
            .expectedContainsInLastField =
                {"Process aborted", "Check failure stack trace", "LogMessage::Fail", "LogMessage::SendToLog"},
        },
        MultilineCase{
            .templateName = "Rust env_logger",
            .expectedMode = ContinuationMode::UntilNextHeader,
            .header = "[2024-04-28T04:02:03Z ERROR myapp] panicked at 'boom'",
            .continuationLines =
                {
                    "stack backtrace:",
                    "   0: rust_begin_unwind",
                    "             at /rustc/foo/library/std/src/panicking.rs:597:5",
                    "   1: core::panicking::panic_fmt",
                    "note: run with `RUST_BACKTRACE=full` for a verbose trace",
                },
            .nextHeader = "[2024-04-28T04:02:04Z INFO myapp] restarted",
            .lastField = "message",
            .expectedContainsInLastField =
                {"panicked at 'boom'", "stack backtrace:", "rust_begin_unwind", "panic_fmt", "RUST_BACKTRACE=full"},
        },
        MultilineCase{
            .templateName = "Ruby on Rails",
            .expectedMode = ContinuationMode::UntilNextHeader,
            .header = "E, [2024-04-28T04:02:05.456789 #12345] ERROR -- : NoMethodError (undefined method for nil)",
            .continuationLines =
                {
                    "/app/controllers/users_controller.rb:12:in show",
                    "/app/controllers/application_controller.rb:5:in block",
                    "/gems/actionpack-7.0.4/lib/action_controller/metal/basic_implicit_render.rb:6:in send_action",
                },
            .nextHeader = "I, [2024-04-28T04:02:06.000000 #12345]  INFO -- : Completed 500 in 42ms",
            .lastField = "message",
            .expectedContainsInLastField = {
                "NoMethodError", "users_controller.rb:12", "application_controller.rb:5", "basic_implicit_render.rb:6"
            },
        },
    };

    for (const MultilineCase &tc : cases)
    {
        ExpectMultilineTemplateFolds(tc);
    }
}

TEST_CASE("Every shipped template's continuation contract stays in sync with its pattern", "[regex_templates]")
{
    for (const RegexTemplate &t : RegexTemplateCatalog::Builtin().Builtins())
    {
        INFO("template: " << t.name);
        if (t.continuation != ContinuationMode::None)
        {
            CHECK(t.regex.pattern.contains("(?<"));
        }
        if (!t.regex.headerAnchor.empty())
        {
            CHECK(t.continuation == ContinuationMode::UntilNextHeader);
        }
    }
}

TEST_CASE("Every built-in template passes the regex checks", "[regex_templates]")
{
    // Reading a template runs both checks, so this covers each shipped file, including one the catalog would leave out.
    for (const auto &entry : loglib::internal::EmbeddedBuiltinRegexTemplates())
    {
        INFO("template file: " << entry.source);
        CHECK_NOTHROW(ParseRegexTemplate(entry.json));
    }
}

TEST_CASE("Several threads can detect with the same new catalog at once", "[regex_templates]")
{
    // The first Detect on a catalog compiles its patterns. Starting the threads together on a fresh catalog makes them
    // race for that first use.
    const RegexTemplate userTemplate{
        .name = "Concurrent user template",
        .regex = {.pattern = R"(^(?<word>zzz\w+)$)"},
        .sampleLines = {"zzzone", "zzztwo"},
        .autoDetect = true,
        .priority = 200,
        .description = "",
    };

    const std::string syslog = "Apr 28 04:02:03 host-a systemd: System starting\n"
                               "Jun 27 01:47:20 host-b configd[17]: network changed\n";
    const std::string custom = "zzzone\nzzztwo\n";

    constexpr int THREAD_COUNT = 4;
    constexpr int ROUNDS = 50;
    std::atomic<int> wrongDetections{0};
    for (int round = 0; round < ROUNDS; ++round)
    {
        const RegexTemplateCatalog catalog = CatalogWith({userTemplate});
        std::atomic<bool> go{false};
        std::vector<std::thread> threads;
        threads.reserve(THREAD_COUNT);
        for (int i = 0; i < THREAD_COUNT; ++i)
        {
            threads.emplace_back([&] {
                while (!go.load(std::memory_order_acquire))
                {
                    std::this_thread::yield();
                }
                const RegexTemplate *builtin = catalog.Detect(syslog);
                const RegexTemplate *extra = catalog.Detect(custom);
                if (builtin == nullptr || builtin->name != "Syslog (RFC3164)" || extra == nullptr ||
                    extra->name != "Concurrent user template")
                {
                    wrongDetections.fetch_add(1, std::memory_order_relaxed);
                }
            });
        }
        go.store(true, std::memory_order_release);
        for (std::thread &thread : threads)
        {
            thread.join();
        }
    }

    CHECK(wrongDetections.load() == 0);
}

TEST_CASE("RegexTemplateCatalog lists built-ins in priority order and extras after them", "[regex_templates]")
{
    const RegexTemplateCatalog &builtin = RegexTemplateCatalog::Builtin();
    REQUIRE_FALSE(builtin.Builtins().empty());
    CHECK(builtin.Extras().empty());
    CHECK(builtin.BuiltinSlugs().size() == builtin.Builtins().size());
    CHECK(builtin.Templates().size() == builtin.Builtins().size());
    CHECK(std::ranges::is_sorted(builtin.Builtins(), {}, &RegexTemplate::priority));

    RegexTemplate low;
    low.name = "low";
    low.regex.pattern = R"(^(?<a>low.*)$)";
    low.priority = 150;
    RegexTemplate highFirst;
    highFirst.name = "high first";
    highFirst.regex.pattern = R"(^(?<a>hf.*)$)";
    highFirst.priority = 1;
    RegexTemplate highSecond;
    highSecond.name = "high second";
    highSecond.regex.pattern = R"(^(?<a>hs.*)$)";
    highSecond.priority = 1;

    const RegexTemplateCatalog merged = builtin.WithExtras({low, highFirst, highSecond});
    REQUIRE(merged.Extras().size() == 3);
    // Extras are sorted by priority and equal priorities keep their order.
    CHECK(merged.Extras()[0].name == "high first");
    CHECK(merged.Extras()[1].name == "high second");
    CHECK(merged.Extras()[2].name == "low");
    // Built-ins stay first whatever the priority of the extras.
    CHECK(merged.Builtins().size() == builtin.Builtins().size());
    REQUIRE(merged.Templates().size() == builtin.Builtins().size() + 3);
    CHECK(merged.Templates()[builtin.Builtins().size()].name == "high first");
    // The catalog it was made from is not changed.
    CHECK(builtin.Extras().empty());
}

TEST_CASE("RegexTemplateCatalog finds templates by slug and pattern", "[regex_templates]")
{
    const RegexTemplateCatalog &builtin = RegexTemplateCatalog::Builtin();
    const std::span<const std::string> slugs = builtin.BuiltinSlugs();
    for (std::size_t i = 0; i < slugs.size(); ++i)
    {
        INFO("slug: " << slugs[i]);
        CHECK_FALSE(slugs[i].empty());
        CHECK_FALSE(slugs[i].ends_with(".json"));
        CHECK(builtin.FindBuiltinBySlug(slugs[i]) == &builtin.Builtins()[i]);
    }
    CHECK(builtin.FindBuiltinBySlug("no_such_slug") == nullptr);
    CHECK(builtin.FindBuiltinBySlug("") == nullptr);
}

TEST_CASE("Copies of a catalog share their templates and keep working", "[regex_templates]")
{
    RegexTemplate custom;
    custom.name = "Copy test";
    custom.regex.pattern = R"(^(?<a>cpy\d+)$)";
    custom.priority = 5;

    std::optional<RegexTemplateCatalog> original = CatalogWith({custom});
    const RegexTemplateCatalog copy = *original;
    // Compile on the original first. The copy uses the same compiled patterns.
    REQUIRE(original->Detect("cpy1\ncpy2\n") != nullptr);
    original.reset();

    // Pointers from a copy stay valid after the original is gone.
    const RegexTemplate *found = copy.Detect("cpy3\ncpy4\n");
    REQUIRE(found != nullptr);
    CHECK(found->name == "Copy test");
    CHECK(copy.FindByPattern(custom.regex.pattern) == found);
}

TEST_CASE("Detect returns nothing for an empty sample and for a single line", "[regex_templates]")
{
    const RegexTemplateCatalog &builtin = RegexTemplateCatalog::Builtin();
    CHECK(builtin.Detect({}) == nullptr);
    CHECK(builtin.Detect("Apr 28 04:02:03 host-a systemd: System starting\n") == nullptr);
    CHECK(builtin.Detect("nothing here matches\nand nothing here either\n") == nullptr);
}
