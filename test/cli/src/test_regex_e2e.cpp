#include "slp_process.hpp"

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using slp::test::CommandResult;
using slp::test::FixturesDir;
using slp::test::RunSlp;

namespace
{

constexpr std::string_view PLAIN_LOG = "INFO one\nERROR two\nINFO three\n";
constexpr std::string_view PATTERN = R"(^(?<level>[A-Z]+) (?<message>.*)$)";
constexpr std::string_view TEMPLATE =
    R"({"name":"House Format","pattern":"^(?<level>[A-Z]+) (?<message>.*)$","description":"ours"})";

/** Runs a command on a source with the user templates of a directory. */
[[nodiscard]] CommandResult Run(
    std::string command,
    const std::filesystem::path &templates,
    const std::vector<std::string> &extra,
    const std::filesystem::path &source
)
{
    std::vector<std::string> args = {std::move(command), "--tz", "UTC", "--template-dir", templates.string()};
    args.insert(args.end(), extra.begin(), extra.end());
    args.push_back(source.string());
    return RunSlp(args);
}

} // namespace

TEST_CASE("slp reads a log with a pattern given as --regex", "[cli][e2e][regex]")
{
    const test_common::TempDir dir("regex");
    const auto log = dir.Write("plain.log", PLAIN_LOG);
    const std::string pattern(PATTERN);

    const CommandResult query =
        Run("query",
            dir.Path(),
            {"--regex", pattern, "--min-level", "error", "-t", "csv", "--columns", "level,message"},
            log);
    INFO(query.err);
    CHECK(query.exitCode == 0);
    CHECK(query.out == "level,message\nERROR,two\n");

    // The pattern may come with the format it implies.
    CHECK(Run("query", dir.Path(), {"-f", "regex", "--regex", pattern, "--count"}, log).out == "3\n");

    const CommandResult tail = Run("tail", dir.Path(), {"--regex", pattern, "--max-rows", "1", "--for", "20s"}, log);
    INFO(tail.err);
    CHECK(tail.exitCode == 0);
    CHECK(tail.out.contains("\"message\":\"one\""));
}

TEST_CASE("slp reads a log with a built-in template named in any letter case", "[cli][e2e][regex]")
{
    const auto log = FixturesDir() / "apache_error.log";
    const auto templates = FixturesDir() / "empty_templates";
    for (const char *slug : {"apache_error", "Apache_Error"})
    {
        INFO(slug);
        const CommandResult query = Run("query", templates, {"--regex-template", slug, "--count"}, log);
        INFO(query.err);
        CHECK(query.exitCode == 0);
        CHECK(query.out == "4\n");
    }
}

TEST_CASE("slp finds a user template by its file name and by its name", "[cli][e2e][regex]")
{
    const test_common::TempDir dir("regex_user");
    const auto log = dir.Write("plain.log", PLAIN_LOG);
    // The extension in capitals is listed by slp formats, so it has to work here too.
    (void)dir.Write("first.json", TEMPLATE);
    (void)dir.Write("second.JSON", TEMPLATE);
    for (const char *slug : {"first", "FIRST", "second", "house format"})
    {
        INFO(slug);
        const CommandResult query = Run("query", dir.Path(), {"--regex-template", slug, "--count"}, log);
        INFO(query.err);
        CHECK(query.exitCode == 0);
        CHECK(query.out == "3\n");
    }
}

TEST_CASE("slp takes the first of two user templates whose names differ only in letter case", "[cli][e2e][regex]")
{
    const test_common::TempDir dir("regex_case");
    const auto log = dir.Write("plain.log", PLAIN_LOG);
    // Capitals sort first. Where the file system ignores letter case, the second write replaces the first file.
    (void)dir.Write("Twin.json", "{");
    (void)dir.Write("TWIN.json", TEMPLATE);
    const CommandResult query = Run("query", dir.Path(), {"--regex-template", "twin", "--count"}, log);
    INFO(query.err);
    CHECK(query.exitCode == 0);
    CHECK(query.out == "3\n");
}

TEST_CASE("slp prefers the user template that is spelled as typed", "[cli][e2e][regex]")
{
    const test_common::TempDir dir("regex_spelling");
    const auto log = dir.Write("plain.log", PLAIN_LOG);
    // Capitals sort first, so only the spelling can choose the second file.
    (void)dir.Write("Twin.json", "{");
    (void)dir.Write("twin.JSON", TEMPLATE);
    // A directory is no template, whatever its name is.
    std::filesystem::create_directory(dir.Path() / "folder.JSON");

    const CommandResult query = Run("query", dir.Path(), {"--regex-template", "twin", "--count"}, log);
    INFO(query.err);
    CHECK(query.exitCode == 0);
    CHECK(query.out == "3\n");
    CHECK(RunSlp({"formats", "--template-dir", dir.Path().string(), "--show", "twin"}).exitCode == 0);

    const CommandResult folder = Run("query", dir.Path(), {"--regex-template", "folder"}, log);
    CHECK(folder.exitCode == 2);
    CHECK(folder.err.contains("unknown regex template slug 'folder'"));
}

TEST_CASE("slp refuses a template it cannot use", "[cli][e2e][regex]")
{
    const test_common::TempDir dir("regex_bad");
    const auto log = dir.Write("plain.log", PLAIN_LOG);
    (void)dir.Write("broken.json", "{");
    for (const char *command : {"query", "tail"})
    {
        INFO(command);
        const CommandResult unknown = Run(command, dir.Path(), {"--regex-template", "nope"}, log);
        CHECK(unknown.exitCode == 2);
        CHECK(unknown.err.contains("unknown regex template slug 'nope'"));

        const CommandResult noDirectory = Run(command, dir.Path() / "none", {"--regex-template", "nope"}, log);
        CHECK(noDirectory.exitCode == 2);
        CHECK(noDirectory.err.contains("unknown regex template slug 'nope'"));

        const CommandResult broken = Run(command, dir.Path(), {"--regex-template", "broken"}, log);
        CHECK(broken.exitCode == 2);
        CHECK(broken.err.contains("could not parse regex template"));

        const CommandResult missing = Run(command, dir.Path(), {"--format", "regex"}, log);
        CHECK(missing.exitCode == 2);
        CHECK(missing.err.contains("requires '--regex' or '--regex-template'"));
    }
}

TEST_CASE("slp reads a source in the format that --format names or refuses it", "[cli][e2e][regex]")
{
    const test_common::TempDir dir("pinned");
    const auto logfmt = dir.Write("a.log", "level=info msg=one\nlevel=error msg=two\n");
    const auto csv = dir.Write("a.csv", "level,msg\ninfo,one\nerror,two\n");
    const auto json = dir.Write("a.jsonl", "{\"level\":\"info\"}\n");
    const auto plain = dir.Write("plain.log", PLAIN_LOG);

    CHECK(Run("query", dir.Path(), {"-f", "logfmt", "--count"}, logfmt).out == "2\n");
    CHECK(Run("query", dir.Path(), {"-f", "csv", "--count", "--batch-size", "1KiB"}, csv).out == "2\n");
    CHECK(Run("validate", dir.Path(), {"-f", "csv"}, csv).out.contains("format: csv"));

    const std::vector<std::pair<const char *, std::filesystem::path>> mismatches = {{"json", plain}, {"logfmt", json}};
    for (const auto &[format, source] : mismatches)
    {
        INFO(format);
        const CommandResult refused = Run("query", dir.Path(), {"-f", format}, source);
        CHECK(refused.exitCode == 3);
        CHECK(refused.err.contains(std::string("was rejected by the ") + format + " parser"));
    }
}
