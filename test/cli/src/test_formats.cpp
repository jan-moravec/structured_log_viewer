#include "captured_console.hpp"
#include "commands.hpp"
#include "options.hpp"

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

namespace
{

[[nodiscard]] std::expected<slp::Options, slp::UsageError> Parse(const std::vector<std::string> &words)
{
    std::vector<std::string> owned = words;
    std::vector<char *> argv;
    argv.reserve(owned.size());
    for (std::string &word : owned)
    {
        argv.push_back(word.data());
    }
    return slp::ParseArguments(static_cast<int>(argv.size()), argv.data());
}

[[nodiscard]] slp::test::Captured RenderFormats(const slp::Options &options)
{
    return slp::test::Capture(options, [&options](slp::Console &console) {
        return slp::RunFormats(std::get<slp::FormatsOptions>(options.command), options.global, console);
    });
}

} // namespace

TEST_CASE("formats lists parsers and built-in slugs", "[cli][formats]")
{
    const auto parsed = Parse({"slp", "formats"});
    REQUIRE(parsed.has_value());
    const slp::test::Captured rendered = RenderFormats(*parsed);
    CHECK(rendered.exitCode == 0);
    CHECK(rendered.out.contains("auto"));
    CHECK(rendered.out.contains("json"));
    CHECK(rendered.out.contains("logfmt"));
    CHECK(rendered.out.contains("csv"));
    CHECK(rendered.out.contains("apache_combined"));
    CHECK(rendered.err.empty());
}

TEST_CASE("formats json and --show", "[cli][formats]")
{
    const auto asJson = Parse({"slp", "formats", "--output-format", "json"});
    REQUIRE(asJson.has_value());
    const slp::test::Captured json = RenderFormats(*asJson);
    CHECK(json.exitCode == 0);
    CHECK(json.out.contains("\"slug\": \"apache_combined\""));
    CHECK(json.out.contains("\"id\": \"regex\""));

    const auto show = Parse({"slp", "formats", "--show", "syslog_rfc3164"});
    REQUIRE(show.has_value());
    const slp::test::Captured shown = RenderFormats(*show);
    CHECK(shown.exitCode == 0);
    CHECK(shown.out.contains("pattern"));

    const auto missing = Parse({"slp", "formats", "--show", "no-such-template"});
    REQUIRE(missing.has_value());
    const slp::test::Captured failed = RenderFormats(*missing);
    CHECK(failed.exitCode == 2);
    CHECK(failed.err.contains("no-such-template"));
    CHECK(failed.out.empty());
}

TEST_CASE("formats --user marks a shadowing template", "[cli][formats]")
{
    const test_common::TempDir dir("formats");
    {
        std::ofstream out(dir.Path() / "mine.json", std::ios::binary);
        out << R"({"name":"Apache/nginx Combined Log Format","pattern":"^(?<message>x)$","description":"user copy"})";
    }
    const auto parsed =
        Parse({"slp", "--template-dir", dir.Path().string(), "formats", "--user", "--output-format", "text"});
    REQUIRE(parsed.has_value());
    const slp::test::Captured rendered = RenderFormats(*parsed);
    CHECK(rendered.exitCode == 0);
    CHECK(rendered.out.contains("mine"));
    CHECK(rendered.out.contains("shadows apache_combined"));
    CHECK(rendered.out.contains("priority 100"));
}

TEST_CASE("formats --show finds a template in any letter case and suggests close names", "[cli][formats]")
{
    const test_common::TempDir dir("formats_show");
    const auto show = [&dir](const std::string &slug, const std::vector<std::string> &extra = {}) {
        std::vector<std::string> words = {"slp", "--template-dir", dir.Path().string(), "formats", "--show", slug};
        words.insert(words.end(), extra.begin(), extra.end());
        const auto parsed = Parse(words);
        REQUIRE(parsed.has_value());
        return RenderFormats(*parsed);
    };
    // A file with the extension in capitals is a template as well.
    (void)dir.Write("Mine.JSON", R"({"name":"Mine","pattern":"^(?<message>x)$","description":"first\nsecond"})");
    (void)dir.Write("syslog_rfc3164.json", R"({"name":"Own","pattern":"^(?<message>own)$","description":"d"})");

    for (const char *slug : {"Mine", "mine"})
    {
        const slp::test::Captured mine = show(slug);
        INFO(mine.err);
        CHECK(mine.exitCode == 0);
        CHECK(mine.out.contains("(?<message>x)"));
        CHECK(mine.out.ends_with('\n'));
    }

    // A built-in template wins over a user template with the same slug unless --user is given.
    CHECK_FALSE(show("SYSLOG_RFC3164").out.contains("(?<message>own)"));
    CHECK(show("syslog_rfc3164", {"--user"}).out.contains("(?<message>own)"));
    CHECK(show("apache_combined", {"--user"}).exitCode == 0);

    const slp::test::Captured close = show("APACHE_COMBINE");
    CHECK(close.exitCode == 2);
    CHECK(close.err.contains("closest matches are apache_combined"));
    CHECK(show("syslog").err.contains("syslog_rfc3164, "));
    // Every slug with this letter is close, and only the best five are named.
    CHECK(std::ranges::count(show("a").err, ',') == 4);
}

TEST_CASE("formats --user skips files that are not templates and warns about broken ones", "[cli][formats]")
{
    const test_common::TempDir dir("formats_broken");
    (void)dir.Write("broken.json", "{");
    (void)dir.Write("notes.txt", "text");
    (void)dir.Write("good.json", R"({"name":"Good","pattern":"^(?<message>x)$","description":"first\nsecond"})");
    const auto parsed = Parse({"slp", "--template-dir", dir.Path().string(), "formats", "--user"});
    REQUIRE(parsed.has_value());
    const slp::test::Captured rendered = RenderFormats(*parsed);
    CHECK(rendered.exitCode == 0);
    CHECK(rendered.out.contains("good  Good"));
    CHECK(rendered.out.contains("first  priority"));
    CHECK_FALSE(rendered.out.contains("notes"));
    CHECK(rendered.err.contains("skipped template 'broken.json'"));

    // A directory that does not exist holds no templates.
    const auto missing = Parse({"slp", "--template-dir", (dir.Path() / "none").string(), "formats", "--user"});
    REQUIRE(missing.has_value());
    const slp::test::Captured none = RenderFormats(*missing);
    CHECK(none.exitCode == 0);
    CHECK_FALSE(none.out.contains("User regex templates"));
}
