#include <loglib/core/error.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>
#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>

#ifndef _WIN32
#include <unistd.h>
#endif

using namespace loglib;

namespace
{

RegexTemplate MakeExampleTemplate()
{
    RegexTemplate t;
    t.name = "Example template";
    t.regex.pattern = R"(^(?<level>\w+)\s+(?<message>.*)$)";
    t.sampleLines = {"info hello", "warn world"};
    t.autoDetect = true;
    t.priority = 25;
    t.description = "Hand-written for the round-trip test.";
    t.continuation = ContinuationMode::Indented;
    t.regex.headerAnchor = R"(^\w+)";
    return t;
}

} // namespace

TEST_CASE("RegexTemplate JSON round-trip preserves every field", "[regex_template_io]")
{
    const RegexTemplate original = MakeExampleTemplate();

    const std::string json = SerializeRegexTemplate(original);
    const RegexTemplate reloaded = ParseRegexTemplate(json);

    CHECK(reloaded.name == original.name);
    CHECK(reloaded.regex.pattern == original.regex.pattern);
    REQUIRE(reloaded.sampleLines.size() == original.sampleLines.size());
    CHECK(reloaded.sampleLines[0] == original.sampleLines[0]);
    CHECK(reloaded.sampleLines[1] == original.sampleLines[1]);
    CHECK(reloaded.autoDetect == original.autoDetect);
    CHECK(reloaded.priority == original.priority);
    CHECK(reloaded.description == original.description);
    CHECK(reloaded.continuation == original.continuation);
    CHECK(reloaded.regex.headerAnchor == original.regex.headerAnchor);
}

TEST_CASE("ContinuationMode name / parse helpers round-trip", "[regex_template_io]")
{
    CHECK(ContinuationModeName(ContinuationMode::None) == "none");
    CHECK(ContinuationModeName(ContinuationMode::Indented) == "indented");
    CHECK(ContinuationModeName(ContinuationMode::UntilNextHeader) == "untilNextHeader");

    CHECK(ParseContinuationMode("none") == ContinuationMode::None);
    CHECK(ParseContinuationMode("indented") == ContinuationMode::Indented);
    CHECK(ParseContinuationMode("untilNextHeader") == ContinuationMode::UntilNextHeader);
    CHECK_FALSE(ParseContinuationMode("bogus").has_value());
    CHECK_FALSE(ParseContinuationMode("").has_value());
}

TEST_CASE("RegexTemplate JSON parse fills defaults for absent fields", "[regex_template_io]")
{
    // Optional fields take the defaults documented on the members: autoDetect is true, the priority is
    // USER_TEMPLATE_DEFAULT_PRIORITY and the description is empty.
    constexpr std::string_view K_MINIMAL_JSON = R"({
        "name": "Minimal template",
        "pattern": "^(?<msg>.*)$",
        "sampleLines": ["one line"]
    })";

    const RegexTemplate parsed = ParseRegexTemplate(K_MINIMAL_JSON);
    CHECK(parsed.name == "Minimal template");
    CHECK(parsed.regex.pattern == "^(?<msg>.*)$");
    REQUIRE(parsed.sampleLines.size() == 1);
    CHECK(parsed.sampleLines[0] == "one line");
    CHECK(parsed.autoDetect == true);
    CHECK(parsed.priority == USER_TEMPLATE_DEFAULT_PRIORITY);
    CHECK(parsed.description.empty());
    CHECK(parsed.continuation == ContinuationMode::None);
    CHECK(parsed.regex.headerAnchor.empty());
}

TEST_CASE("RegexTemplate JSON parse rejects an unknown key and names it", "[regex_template_io]")
{
    constexpr std::string_view K_UNKNOWN_KEY_JSON = R"({
        "name": "Unknown key template",
        "pattern": "^(?<msg>.*)$",
        "sampleLines": ["x"],
        "futureField": {"someNested": [1, 2, 3]}
    })";

    CHECK_THROWS_MATCHES(
        ParseRegexTemplate(K_UNKNOWN_KEY_JSON),
        FormatError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("futureField"))
    );
}

TEST_CASE("RegexTemplate JSON parse throws FormatError on malformed input", "[regex_template_io]")
{
    constexpr std::string_view K_BROKEN_JSON = R"({"name": "broken")";
    CHECK_THROWS_MATCHES(
        ParseRegexTemplate(K_BROKEN_JSON),
        FormatError,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("Invalid regex template JSON"))
    );
}

TEST_CASE("WithExtras exposes user entries to FindByPattern", "[regex_template_io]")
{
    // FindByPattern searches the built-ins and the extras of a catalog. The catalog the extras were added to finds the
    // pattern, and the catalog it was made from does not.
    const RegexTemplate extra{
        .name = "User-defined demo",
        .regex = {.pattern = R"(^USER\s+(?<id>\d+)$)"},
        .sampleLines = {"USER 1"},
        .autoDetect = false,
        .priority = 50,
        .description = "",
    };

    REQUIRE(RegexTemplateCatalog::Builtin().FindByPattern(extra.regex.pattern) == nullptr);

    const RegexTemplateCatalog withExtra = RegexTemplateCatalog::Builtin().WithExtras({extra});

    const RegexTemplate *found = withExtra.FindByPattern(extra.regex.pattern);
    REQUIRE(found != nullptr);
    CHECK(found->name == extra.name);
    CHECK(found->autoDetect == false);
    CHECK(found->priority == 50);

    CHECK(RegexTemplateCatalog::Builtin().FindByPattern(extra.regex.pattern) == nullptr);
}

TEST_CASE("A regex template file keeps its flat keys", "[regex_template_io]")
{
    RegexTemplate tmpl;
    tmpl.name = "Flat";
    tmpl.regex = {.pattern = R"(^(?<a>.*)$)", .headerAnchor = "^x"};
    tmpl.continuation = ContinuationMode::UntilNextHeader;

    const std::string json = SerializeRegexTemplate(tmpl);
    CHECK(json.contains("\"pattern\""));
    CHECK(json.contains("\"continuationMode\""));
    CHECK(json.contains("\"headerAnchor\""));
    CHECK_FALSE(json.contains("\"regex\""));

    const RegexTemplate parsed = ParseRegexTemplate(json);
    CHECK(parsed.regex == tmpl.regex);
}

TEST_CASE("RegexTemplate JSON parse rejects a pattern or header anchor that the checks refuse", "[regex_template_io]")
{
    struct Refused
    {
        std::string_view json;
        std::string_view reason;
    };
    for (const Refused &refused : {
             Refused{.json = R"({"name": "Broken", "pattern": "(?<a"})", .reason = "Pattern compile failed"},
             Refused{.json = R"({"name": "Broken", "pattern": "^(.*)$"})", .reason = "named capture groups"},
             Refused{.json = R"({"name": "Broken"})", .reason = "non-empty pattern"},
             Refused{
                 .json = R"({"name": "Broken", "pattern": "^(?<a>.*)$", "headerAnchor": "("})",
                 .reason = "Header anchor compile failed",
             },
         })
    {
        INFO("json: " << refused.json);
        CHECK_THROWS_MATCHES(
            ParseRegexTemplate(refused.json),
            FormatError,
            Catch::Matchers::MessageMatches(
                Catch::Matchers::ContainsSubstring("'Broken'") &&
                Catch::Matchers::ContainsSubstring(std::string(refused.reason))
            )
        );
    }
}

TEST_CASE("A template path that is a file gives an error", "[regex_template_io]")
{
    const test_common::TempDir dir("regex_templates_file");
    const auto file = dir.Write("templates.json", "{}");

    const auto loaded = LoadRegexTemplatesFromDirectory(file);

    CHECK(loaded.templates.empty());
    REQUIRE(loaded.errors.size() == 1);
    CHECK(loaded.errors[0].contains("not a directory"));
}

#ifndef _WIN32
TEST_CASE("A template that cannot be read does not stop the others", "[regex_template_io]")
{
    if (::geteuid() == 0)
    {
        SKIP("root reads a file whatever its permissions are");
    }
    const test_common::TempDir dir("regex_templates_locked");
    const auto locked = dir.Write("locked.json", R"({"name": "Locked", "pattern": "^(?<a>.*)$"})");
    (void)dir.Write("open.json", R"({"name": "Open", "pattern": "^(?<b>.*)$"})");
    std::filesystem::permissions(locked, std::filesystem::perms::none);

    const auto loaded = LoadRegexTemplatesFromDirectory(dir.Path());

    REQUIRE(loaded.templates.size() == 1);
    CHECK(loaded.templates[0].name == "Open");
    REQUIRE(loaded.errors.size() == 1);
    CHECK(loaded.errors[0].contains("Cannot read regex template"));
}
#endif
