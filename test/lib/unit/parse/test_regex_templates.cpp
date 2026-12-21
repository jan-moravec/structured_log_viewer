#include <loglib_test/common.hpp>
#include <loglib_test/parse_only.hpp>

#include <loglib/core/log_data.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/internal/embedded_regex_templates.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/regex_pattern_checks.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <test_common/log_line_debug.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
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

namespace
{

/// Slugify @p name into something safe to use as a file basename:
/// the built-in template names contain `/` and other punctuation
/// that would be interpreted as path separators by `TestLogFile`.
std::string SlugifyName(std::string_view name)
{
    std::string slug{name};
    std::ranges::replace_if(
        slug, [](char c) { return !static_cast<bool>(std::isalnum(static_cast<unsigned char>(c))); }, '_'
    );
    return slug;
}

/// Drive @p pattern through the regex format over a synthetic file
/// of @p lines. Wraps the static pipeline plus the
/// `ParseFile`-style sink so we can assert on row /
/// error counts directly. Returns the `ParseResult`.
ParseResult ParseLinesWith(std::string_view pattern, std::span<const std::string> lines, std::string_view filePath)
{
    std::string content;
    for (const std::string &line : lines)
    {
        content.append(line);
        content.push_back('\n');
    }
    const MemoryLogFile file{std::string(filePath)};
    file.Write(content);

    const loglib::FormatSpec format = RegexSpec({.pattern = std::string(pattern)});
    return ParseSource(format, file.OpenSource());
}

/// The template that detection picks for the head of @p file, or nullopt.
std::optional<RegexTemplate> DetectTemplate(
    const std::filesystem::path &file, const RegexTemplateCatalog &catalog = RegexTemplateCatalog::Builtin()
)
{
    const RegexTemplate *found = catalog.Detect(ReadProbeHead(file));
    return found != nullptr ? std::optional<RegexTemplate>(*found) : std::nullopt;
}

/// The template that detection picks for @p sample, or nullopt.
std::optional<RegexTemplate> DetectTemplateIn(
    std::string_view sample, const RegexTemplateCatalog &catalog = RegexTemplateCatalog::Builtin()
)
{
    const RegexTemplate *found = catalog.Detect(sample);
    return found != nullptr ? std::optional<RegexTemplate>(*found) : std::nullopt;
}

/// A catalog with @p extras after the built-in templates.
RegexTemplateCatalog CatalogWith(std::vector<RegexTemplate> extras)
{
    return RegexTemplateCatalog::Builtin().WithExtras(std::move(extras));
}

} // namespace

TEST_CASE("Built-in regex templates compile and parse their sample lines [regex_templates]", "[regex_templates]")
{
    // For every built-in entry: compile the pattern and assert
    // that every sample line emits exactly one row (no errors).
    // Doubles as a syntax check (PCRE2 wouldn't compile a
    // malformed pattern) and a behavioural check (named groups
    // wired as the template documents).
    const auto builtins = RegexTemplateCatalog::Builtin().Builtins();
    REQUIRE_FALSE(builtins.empty());

    for (const RegexTemplate &t : builtins)
    {
        INFO("template: " << t.name);
        REQUIRE_FALSE(t.sampleLines.empty());

        // ParseFile needs at least two non-blank lines or the
        // regex auto-detect probe declines. Drive the
        // pinned-pattern the regex format directly so single-sample
        // templates still parse.
        const ParseResult result = ParseLinesWith(
            t.regex.pattern,
            std::span<const std::string>(t.sampleLines),
            "regex_templates_" + SlugifyName(t.name) + ".log"
        );
        CHECK(result.errors.empty());
        CHECK(result.data.Lines().size() == t.sampleLines.size());
    }
}

TEST_CASE("Detect identifies syslog samples [regex_templates]", "[regex_templates]")
{
    // Cross-template check: syslog samples aren't misidentified
    // as one of the other formats. The probe scans templates in
    // registry order and the first hit wins.
    const TestLogFile file{"regex_templates_detect.log"};
    file.Write(
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Jun 27 01:47:20 host-b configd[17]: network changed\n"
    );
    const auto detected = DetectTemplate(file.GetFilePath());
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");
}

TEST_CASE("Detect identifies Apache CLF samples [regex_templates]", "[regex_templates]")
{
    const TestLogFile file{"regex_templates_detect_clf.log"};
    file.Write(
        R"(127.0.0.1 - frank [10/Oct/2000:13:55:36 -0700] "GET /apache_pb.gif HTTP/1.0" 200 2326)"
        "\n"
        R"(10.1.10.51 - - [23/Dec/2014:21:20:35 +0000] "POST /api/1/rest/foo HTTP/1.1" 200 -)"
        "\n"
    );
    const auto detected = DetectTemplate(file.GetFilePath());
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Apache/nginx Common Log Format");
}

TEST_CASE("Detect identifies every built-in template's sample lines [regex_templates]", "[regex_templates]")
{
    // Exercise full registry detection for every built-in sample.
    // `KNOWN_SHADOWS` records cases where a higher-precedence
    // template (lower numeric priority) intentionally wins.
    struct Shadow
    {
        std::string_view sampleTemplate;
        std::string_view expectedName;
    };
    constexpr std::array<Shadow, 2> KNOWN_SHADOWS{{
        // Java sample lines 2 and 4 use the ISO-8601 `T` / offset
        // shape that Zap's pattern (priority 10) accepts; Java lives
        // at priority 20 so Zap wins the probe.
        {.sampleTemplate = "Java / log4j / SLF4J Logback", .expectedName = "Uber Zap (console)"},
        // spdlog's `[timestamp] [logger] [level] message` shape
        // fits Apache error's generic `[X] [Y] message` grammar
        // (priority 15) with `[logger]` captured as `level`; spdlog
        // itself is priority 20, so Apache error wins.
        {.sampleTemplate = "spdlog", .expectedName = "Apache error log"},
    }};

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

        std::string_view expectedName = t.name;
        // std::array iterator type is implementation-defined -- libstdc++
        // exposes raw pointers, MSVC uses class iterators. Keeping plain
        // `auto` compiles portably; suppress the qualified-auto suggestion
        // that only makes sense on libstdc++.
        const auto shadow = // NOLINT(readability-qualified-auto)
            std::ranges::find_if(KNOWN_SHADOWS, [&](const Shadow &s) {
                return s.sampleTemplate == std::string_view(t.name);
            });
        const bool isShadowed = shadow != KNOWN_SHADOWS.end();
        if (isShadowed)
        {
            expectedName = shadow->expectedName;
        }
        CHECK(detected->name == expectedName);

        // Non-shadowed templates must parse every sample line.
        if (!isShadowed)
        {
            const ParseResult result = ParseLinesWith(
                detected->regex.pattern,
                std::span<const std::string>(t.sampleLines),
                "regex_templates_sweep_" + SlugifyName(t.name) + ".log"
            );
            CHECK(result.errors.empty());
            CHECK(result.data.Lines().size() == t.sampleLines.size());
        }
    }
}

TEST_CASE("FindByPattern round-trips every built-in entry [regex_templates]", "[regex_templates]")
{
    // GUI / config persistence uses this lookup to recover the
    // display name from a saved pattern. Regression guard against
    // a future refactor that changes string identity.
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

TEST_CASE(
    "Built-in regex templates are returned in priority-then-document order [regex_templates]", "[regex_templates]"
)
{
    // The probe loop scans templates in `priority` ascending, so
    // the curated order is load-bearing. Assert the relative
    // order of the Apache-family templates plus the generic
    // fallback to lock the documented "Combined before Common
    // before Apache error before Generic" invariant.
    //
    // Purely structural — behavioural coverage of "the right
    // template wins for an ambiguous file" lives in the existing
    // detect cases.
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

    // Built-in priorities must be set — user templates default
    // to `USER_TEMPLATE_DEFAULT_PRIORITY`, so a built-in at that
    // value would mean someone forgot to curate. All built-ins
    // should be strictly below the user-template default bucket.
    for (const RegexTemplate &t : builtins)
    {
        INFO("template: " << t.name);
        CHECK(t.priority < USER_TEMPLATE_DEFAULT_PRIORITY);
    }
}

TEST_CASE("autoDetect=false templates are excluded from the probe [regex_templates]", "[regex_templates]")
{
    // Register a high-priority (priority=1, would beat every
    // built-in) user template with `autoDetect=false` and a
    // catch-all pattern. The probe must still pick the matching
    // built-in rather than the higher-priority extra. Reset
    // extras on the way out so other test cases don't inherit
    // the registration.
    const RegexTemplate hiddenCatchAll{
        .name = "Hidden catch-all",
        .regex = {.pattern = R"(^(?<line>.*)$)"},
        .sampleLines = {"any line"},
        .autoDetect = false,
        .priority = 1,
        .description = "",
    };
    const RegexTemplateCatalog catalog = CatalogWith({hiddenCatchAll});

    const TestLogFile file{"regex_templates_autodetect_off.log"};
    file.Write(
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Jun 27 01:47:20 host-b configd[17]: network changed\n"
    );
    const auto detected = DetectTemplate(file.GetFilePath(), catalog);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");
}

TEST_CASE(
    "User-registered templates with autoDetect=true participate in the probe [regex_templates]", "[regex_templates]"
)
{
    // Symmetric of the autoDetect=false case: an extra with
    // `autoDetect=true` and a high priority beats a built-in that
    // would otherwise win. The pattern is contrived so it can't
    // mismatch syslog samples used elsewhere.
    const RegexTemplate userTemplate{
        .name = "User priority test",
        .regex = {.pattern = R"(^FOO\s+(?<id>\d+)\s+(?<msg>.*)$)"},
        .sampleLines = {"FOO 1 hello"},
        .autoDetect = true,
        .priority = 5,
        .description = "",
    };
    const RegexTemplateCatalog catalog = CatalogWith({userTemplate});

    const TestLogFile file{"regex_templates_user_priority.log"};
    file.Write(
        "FOO 1 hello\n"
        "FOO 2 world\n"
    );
    const auto detected = DetectTemplate(file.GetFilePath(), catalog);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "User priority test");
}

TEST_CASE("FindByPattern round-trips built-in and user templates [regex_templates]", "[regex_templates]")
{
    // Persistence layer dependency: saved sessions store the raw
    // pattern; `FindByPattern` is what the UI calls to
    // re-derive the display name on load. Sweep the built-in
    // catalog AND a stub user slice so a regression missing
    // either tier fails here loudly.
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

TEST_CASE("Every shipped JSON declares a description [regex_templates]", "[regex_templates]")
{
    // Cheap structural assertion: a built-in without a
    // description would slip past the source-of-truth
    // requirement that every shipped template cites where its
    // pattern came from (lnav, logstash-patterns-core, vendor
    // docs, ...). Text is free-form; only check that something
    // is there.
    for (const RegexTemplate &t : RegexTemplateCatalog::Builtin().Builtins())
    {
        INFO("template: " << t.name);
        CHECK_FALSE(t.description.empty());
    }
}

TEST_CASE("Built-ins probe before user templates regardless of priority [regex_templates]", "[regex_templates]")
{
    // Regression guard for `CompiledProbeSnapshot`'s ordering
    // invariant. `Syslog (RFC3164)` ships with priority=10; a
    // user template with priority=1 (which would outrank every
    // built-in on a priority-only sort) must still lose the
    // probe race for a syslog-shaped file, because the compile
    // cache preserves the two-tier "built-ins first" ordering.
    //
    // The user template's `^.*$` matches every non-blank line,
    // so it would definitely win if the probe ordering broke.
    const RegexTemplate userCatchAll{
        .name = "User catch-all with low priority",
        .regex = {.pattern = R"(^.*$)"},
        .sampleLines = {"any line"},
        .autoDetect = true,
        .priority = 1,
        .description = "",
    };
    const RegexTemplateCatalog catalog = CatalogWith({userCatchAll});

    const TestLogFile file{"regex_templates_builtins_first.log"};
    file.Write(
        "Apr 28 04:02:03 host-a systemd: System starting\n"
        "Jun 27 01:47:20 host-b configd[17]: network changed\n"
    );
    const auto detected = DetectTemplate(file.GetFilePath(), catalog);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");
}

TEST_CASE("Unanchored user templates cannot substring-match the probe [regex_templates]", "[regex_templates]")
{
    // Regression guard for `MatchesFullyForProbe` passing
    // `PCRE2_ANCHORED | PCRE2_ENDANCHORED`. Without those flags
    // a user template like `USER (?<id>\d+)` (no `^...$`) would
    // partial-match any line mentioning `USER 42`, silently
    // claiming files it wasn't meant for and producing junk
    // afterwards. With the anchor flags in place, a substring-
    // only match must fail auto-detect and let the properly
    // anchored syslog template win.
    const RegexTemplate userUnanchored{
        .name = "User unanchored substring",
        .regex = {.pattern = R"(USER\s+(?<id>\d+))"},
        .sampleLines = {"USER 42"},
        .autoDetect = true,
        .priority = 1,
        .description = "",
    };
    const RegexTemplateCatalog catalog = CatalogWith({userUnanchored});

    // Fixture lines mention "USER 42" mid-line so an unanchored
    // probe would match. The anchored probe must refuse and let
    // syslog claim the file.
    const TestLogFile file{"regex_templates_unanchored_user.log"};
    file.Write(
        "Apr 28 04:02:03 host-a systemd: connect USER 42 ok\n"
        "Jun 27 01:47:20 host-b configd[17]: reload USER 42 done\n"
    );
    const auto detected = DetectTemplate(file.GetFilePath(), catalog);
    REQUIRE(detected.has_value());
    CHECK(detected->name == "Syslog (RFC3164)");
}

TEST_CASE(
    "Java template captures logger separately from message for colon-fused lines [regex_templates]", "[regex_templates]"
)
{
    // Regression guard for the `\s*[-:]\s+` separator in the Java
    // template. Logback's default layout uses `logger - message`;
    // log4j and some vendor overrides use the fused-colon shape
    // `logger: message` (no space between the logger name and the
    // colon). The earlier `\s+[-:]?\s+` shape required whitespace
    // on both sides of the separator, so the entire optional
    // logger group failed on colon-fused lines and the message
    // column swallowed the logger name — silent data loss the
    // "Built-in regex templates compile and parse their sample
    // lines" sweep didn't catch because it only asserted a row
    // gets emitted.
    // Look the pattern up out-of-band via the template name
    // rather than hardcoding the pattern string here; if someone
    // renames or reshapes the template we want the test to fail
    // loudly with the assertion below, not silently via a stale
    // pattern literal.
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
    const loglib::FormatSpec format = RegexSpec({.pattern = javaPattern});

    const MemoryLogFile file{"regex_templates_java_colon_fused.log"};
    file.Write(
        "2024-04-28 04:02:05.789 ERROR [pool-1-thread-3] com.example.Worker$Inner: Task failed after 3 retries\n"
        "2024-04-28 04:02:06.123 INFO  [main] com.example.App - Application starting\n"
    );

    const ParseResult result = ParseSource(format, file.OpenSource());
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    // Row 0: colon-fused. `logger` must be the class name, and
    // `message` must be the payload only (no logger prefix folded
    // in).
    const auto row0logger = test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "logger");
    const auto row0message = test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "message");
    REQUIRE(std::holds_alternative<std::string_view>(row0logger));
    CHECK(std::get<std::string_view>(row0logger) == std::string_view{"com.example.Worker$Inner"});
    REQUIRE(std::holds_alternative<std::string_view>(row0message));
    CHECK(std::get<std::string_view>(row0message) == std::string_view{"Task failed after 3 retries"});

    // Row 1: dash-with-spaces, the Logback-default shape. Same
    // expectations — regression guard both shapes symmetrically.
    const auto row1logger = test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "logger");
    const auto row1message = test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "message");
    REQUIRE(std::holds_alternative<std::string_view>(row1logger));
    CHECK(std::get<std::string_view>(row1logger) == std::string_view{"com.example.App"});
    REQUIRE(std::holds_alternative<std::string_view>(row1message));
    CHECK(std::get<std::string_view>(row1message) == std::string_view{"Application starting"});
}

TEST_CASE("Apache error log splits module:level into module and level", "[regex_templates][regex_parser]")
{
    // Apache 2.4 writes `[module:level]`; a bare level would otherwise
    // keep the column from resolving to canonical log levels.
    const RegexTemplate *tmpl = FindTemplateByName("Apache error log");
    REQUIRE(tmpl != nullptr);
    const loglib::FormatSpec format = RegexSpec(tmpl->regex, tmpl->continuation);

    const MemoryLogFile file{"regex_templates_apache_error_module_level.log"};
    file.Write(
        "[Sun Mar 01 00:00:00.017 2026] [authz_core:error] [pid 29982] [client 198.51.100.9:43994] AH01630: denied\n"
        "[Wed Oct 11 14:32:52 2000] [error] [client 127.0.0.1] File does not exist: /var/www/html/foo\n"
    );

    const ParseResult result = ParseSource(format, file.OpenSource());
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const auto row0module = test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "module");
    const auto row0level = test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "level");
    const auto row0client = test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "client");
    REQUIRE(std::holds_alternative<std::string_view>(row0module));
    CHECK(std::get<std::string_view>(row0module) == std::string_view{"authz_core"});
    REQUIRE(std::holds_alternative<std::string_view>(row0level));
    CHECK(std::get<std::string_view>(row0level) == std::string_view{"error"});
    REQUIRE(std::holds_alternative<std::string_view>(row0client));
    CHECK(std::get<std::string_view>(row0client) == std::string_view{"198.51.100.9:43994"});

    // Legacy form: no module, the whole tag is the level.
    const auto row1module = test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "module");
    const auto row1level = test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "level");
    CHECK_FALSE(std::holds_alternative<std::string_view>(row1module));
    REQUIRE(std::holds_alternative<std::string_view>(row1level));
    CHECK(std::get<std::string_view>(row1level) == std::string_view{"error"});
}

TEST_CASE("Apache access logs leave a '-' byte count empty", "[regex_templates][regex_parser]")
{
    // A `-` byte count means no body; capturing it as text would mark the
    // otherwise numeric `bytes` column as mixed.
    for (const std::string_view name : {"Apache/nginx Combined Log Format", "Apache/nginx Common Log Format"})
    {
        CAPTURE(name);
        const RegexTemplate *tmpl = FindTemplateByName(name);
        REQUIRE(tmpl != nullptr);
        const loglib::FormatSpec format = RegexSpec(tmpl->regex, tmpl->continuation);

        const MemoryLogFile file{"regex_templates_apache_dash_bytes.log"};
        const std::string tail = name.contains("Combined") ? R"( "-" "curl/8.5.0")" : "";
        std::string content = R"(10.0.0.1 - - [11/Feb/2013:06:43:36 +0000] "GET /a HTTP/1.1" 200 5778)";
        content.append(tail).append("\n");
        content.append(R"(10.0.0.1 - - [11/Feb/2013:06:43:37 +0000] "HEAD /a HTTP/1.1" 304 -)");
        content.append(tail).append("\n");
        file.Write(content);

        const ParseResult result = ParseSource(format, file.OpenSource());
        REQUIRE(result.errors.empty());
        REQUIRE(result.data.Lines().size() == 2);
        CHECK_FALSE(
            std::holds_alternative<std::monostate>(
                test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "bytes")
            )
        );
        CHECK(
            std::holds_alternative<std::monostate>(
                test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "bytes")
            )
        );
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

    const MemoryLogFile file{"regex_templates_multiline_" + SlugifyName(tc.templateName) + ".log"};
    file.Write(content);

    const loglib::FormatSpec format = RegexSpec(t.regex, t.continuation);
    const ParseResult result = ParseSource(format, file.OpenSource());

    for (const auto &e : result.errors)
    {
        UNSCOPED_INFO("parse error: " << loglib::FormatParseError(e));
    }
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    // Keep LogValue alive while its string_view is used.
    const LogValue joined = test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), tc.lastField);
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

TEST_CASE(
    "Shipped indented-continuation templates fold indented follow-up lines [regex_templates]",
    "[regex_templates][multiline]"
)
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

TEST_CASE(
    "Shipped until-next-header templates fold mixed-indent continuation lines [regex_templates]",
    "[regex_templates][multiline]"
)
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

TEST_CASE(
    "Every shipped template's continuation contract stays in sync with its pattern [regex_templates]",
    "[regex_templates][multiline]"
)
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

TEST_CASE("Every built-in template passes the regex checks [regex_templates]", "[regex_templates][header_anchor]")
{
    // Reading a template runs both checks, so this covers each shipped file, including one the catalog would leave out.
    for (const auto &entry : loglib::internal::EmbeddedBuiltinRegexTemplates())
    {
        INFO("template file: " << entry.source);
        CHECK_NOTHROW(ParseRegexTemplate(entry.json));
    }
}

TEST_CASE("Several threads can detect with the same new catalog at once [regex_templates]", "[regex_templates]")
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

TEST_CASE(
    "RegexTemplateCatalog lists built-ins in priority order and extras after them [regex_templates]",
    "[regex_templates]"
)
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

TEST_CASE("RegexTemplateCatalog finds templates by slug and pattern [regex_templates]", "[regex_templates]")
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

TEST_CASE("Copies of a catalog share their templates and keep working [regex_templates]", "[regex_templates]")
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

TEST_CASE("Detect returns nothing for an empty sample and for a single line [regex_templates]", "[regex_templates]")
{
    const RegexTemplateCatalog &builtin = RegexTemplateCatalog::Builtin();
    CHECK(builtin.Detect({}) == nullptr);
    CHECK(builtin.Detect("Apr 28 04:02:03 host-a systemd: System starting\n") == nullptr);
    CHECK(builtin.Detect("nothing here matches\nand nothing here either\n") == nullptr);
}
