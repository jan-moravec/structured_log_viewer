/** Tests of the regex setup that a parse and the validators share. The validators must report what the setup reports.
 */

#include <loglib/parse/internal/regex_probe.hpp>
#include <loglib/parse/internal/regex_setup.hpp>
#include <loglib/parse/regex_pattern_checks.hpp>

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <string>

using namespace loglib;
using loglib::internal::CompileHeaderAnchor;
using loglib::internal::CompileRegexPattern;

namespace
{

constexpr const char *GOOD_PATTERN = R"(^(?<level>\w+)\s+(?<message>.*)$)";
constexpr const char *NO_GROUPS_PATTERN = R"(^(\w+)\s+(.*)$)";
constexpr const char *BROKEN_PATTERN = R"((?<a)";

} // namespace

TEST_CASE("CompileRegexPattern refuses an empty pattern", "[regex_setup]")
{
    const auto compiled = CompileRegexPattern("");
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().message == "Regex parser requires a non-empty pattern.");
}

TEST_CASE("CompileRegexPattern refuses a pattern that does not compile", "[regex_setup]")
{
    const auto compiled = CompileRegexPattern(BROKEN_PATTERN);
    REQUIRE_FALSE(compiled.has_value());
    CHECK(compiled.error().message.starts_with("Pattern compile failed at offset"));
    CHECK(compiled.error().offset.has_value());
}

TEST_CASE("CompileRegexPattern refuses a pattern without named groups", "[regex_setup]")
{
    const auto compiled = CompileRegexPattern(NO_GROUPS_PATTERN);
    REQUIRE_FALSE(compiled.has_value());
    CHECK(
        compiled.error().message ==
        "Regex pattern has no named capture groups; nothing to put in columns. Use `(?<Name>...)`."
    );
}

TEST_CASE("CompileRegexPattern gives a ready pattern with its groups in pattern order", "[regex_setup]")
{
    const auto compiled = CompileRegexPattern(GOOD_PATTERN);
    REQUIRE(compiled.has_value());
    CHECK(compiled->IsReady());
    REQUIRE(compiled->Schema().groupNames.size() == 2);
    CHECK(compiled->Schema().groupNames[0] == "level");
    CHECK(compiled->Schema().groupNames[1] == "message");
}

/**
 * Without the JIT everything still works, only slower, so no other test notices when a build loses it.
 */
TEST_CASE("PCRE2 has the JIT and a compiled pattern uses it", "[regex_setup]")
{
    uint32_t hasJit = 0;
    REQUIRE(pcre2_config(PCRE2_CONFIG_JIT, &hasJit) == 0);
#ifdef LOGLIB_TEST_SYSTEM_PCRE2
    if (hasJit == 0)
    {
        SKIP("the system PCRE2 is built without the JIT");
    }
#endif
    CHECK(hasJit == 1);

    const auto compiled = CompileRegexPattern(GOOD_PATTERN);
    REQUIRE(compiled.has_value());
    CHECK(compiled->JitCompiled());
}

TEST_CASE("CompileHeaderAnchor accepts an empty anchor and gives no pattern", "[regex_setup]")
{
    const auto anchor = CompileHeaderAnchor("");
    REQUIRE(anchor.has_value());
    CHECK_FALSE(anchor->has_value());
}

TEST_CASE("CompileHeaderAnchor refuses an anchor that does not compile", "[regex_setup]")
{
    const auto anchor = CompileHeaderAnchor(BROKEN_PATTERN);
    REQUIRE_FALSE(anchor.has_value());
    CHECK(anchor.error().message.starts_with("Header anchor compile failed: Pattern compile failed at offset"));
}

TEST_CASE("CompileHeaderAnchor accepts an anchor without named groups", "[regex_setup]")
{
    const auto anchor = CompileHeaderAnchor(R"(^\d{4}-\d{2}-\d{2})");
    REQUIRE(anchor.has_value());
    REQUIRE(anchor->has_value());
    CHECK((*anchor)->IsReady());
}

TEST_CASE("The validators report what the setup reports", "[regex_setup]")
{
    for (const char *pattern : {"", BROKEN_PATTERN, NO_GROUPS_PATTERN, GOOD_PATTERN})
    {
        INFO("pattern: " << pattern);
        const auto compiled = CompileRegexPattern(pattern);
        const auto checked = ValidateRegexPattern(pattern);
        REQUIRE(checked.has_value() == compiled.has_value());
        if (!compiled.has_value())
        {
            CHECK(checked.error().message == compiled.error().message);
            CHECK(checked.error().offset == compiled.error().offset);
        }
    }

    for (const char *anchor : {"", BROKEN_PATTERN, R"(^\d+)"})
    {
        INFO("anchor: " << anchor);
        const auto compiled = CompileHeaderAnchor(anchor);
        const auto checked = ValidateHeaderAnchor(anchor);
        REQUIRE(checked.has_value() == compiled.has_value());
        if (!compiled.has_value())
        {
            CHECK(checked.error().message == compiled.error().message);
            CHECK(checked.error().offset == compiled.error().offset);
        }
    }
}

TEST_CASE("PatternMatchesLine matches a whole line like the detection probe", "[regex_setup]")
{
    const std::string pattern = R"(^(?<word>\w+) (?<rest>\w+)$)";
    CHECK(PatternMatchesLine(pattern, "hello world"));
    CHECK_FALSE(PatternMatchesLine(pattern, "hello world and more"));

    const auto compiled = CompileRegexPattern(pattern);
    REQUIRE(compiled.has_value());
    for (const char *line : {"hello world", "hello world and more", "", "one"})
    {
        INFO("line: " << line);
        CHECK(PatternMatchesLine(pattern, line) == loglib::internal::MatchesWholeLine(*compiled, line));
    }
}
