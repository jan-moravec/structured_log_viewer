#include "slp_process.hpp"

#include <test_common/temp_dir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

using slp::test::FixturesDir;
using slp::test::RunSlp;
using slp::test::RunSlpWithStdin;
using slp::test::ScratchRoot;
using test_common::ReadFile;

namespace
{

[[nodiscard]] std::string EmptyTemplates()
{
    return (FixturesDir() / "empty_templates").string();
}

[[nodiscard]] std::string TwoLines()
{
    return (FixturesDir() / "two_lines.jsonl").string();
}

/** The msg values of five numbered rows, one per second, that slp query prints with the extra arguments. */
[[nodiscard]] std::string NumbersFrom(const std::vector<std::string> &extra)
{
    std::string rows;
    for (int i = 1; i <= 5; ++i)
    {
        rows += R"({"ts":"2024-05-01T14:00:0)" + std::to_string(i) + R"(Z","msg":")" + std::to_string(i) + "\"}\n";
    }
    std::vector<std::string> args = {
        "query",
        "--tz",
        "UTC",
        "--template-dir",
        (FixturesDir() / "empty_templates").string(),
        "-t",
        "csv",
        "--no-header",
        "--columns",
        "msg",
    };
    args.insert(args.end(), extra.begin(), extra.end());
    args.emplace_back("-");
    const auto result = RunSlpWithStdin(args, rows);
    INFO(result.err);
    CHECK(result.exitCode == 0);
    return result.out;
}

} // namespace

TEST_CASE("slp query emits jsonl rows and respects --filter", "[cli][e2e][query]")
{
    const auto fixture = (FixturesDir() / "two_lines.jsonl").string();
    const auto emptyTemplates = (FixturesDir() / "empty_templates").string();
    const auto all = RunSlp({"query", "--tz", "UTC", "--template-dir", emptyTemplates, fixture});
    INFO("stdout:\n" << all.out);
    INFO("stderr:\n" << all.err);
    REQUIRE(all.exitCode == 0);
    REQUIRE(all.out.contains("\"msg\":\"hello\""));
    REQUIRE(all.out.contains("\"msg\":\"boom\""));
    REQUIRE(!all.err.contains("slp:"));

    const auto filtered =
        RunSlp({"query", "--tz", "UTC", "--template-dir", emptyTemplates, "--filter", "level:error", fixture});
    INFO("stdout:\n" << filtered.out);
    INFO("stderr:\n" << filtered.err);
    REQUIRE(filtered.exitCode == 0);
    REQUIRE(filtered.out.contains("\"msg\":\"boom\""));
    REQUIRE(!filtered.out.contains("\"msg\":\"hello\""));
}

TEST_CASE("slp query --count and empty results", "[cli][e2e][query]")
{
    const auto fixture = (FixturesDir() / "two_lines.jsonl").string();
    const auto emptyTemplates = (FixturesDir() / "empty_templates").string();
    const auto counted = RunSlp({"query", "--tz", "UTC", "--template-dir", emptyTemplates, "--count", fixture});
    INFO("stdout:\n" << counted.out);
    INFO("stderr:\n" << counted.err);
    REQUIRE(counted.exitCode == 0);
    REQUIRE(counted.out == "2\n");

    const auto empty =
        RunSlp({"query", "--tz", "UTC", "--template-dir", emptyTemplates, "--filter", "msg:missing", fixture});
    REQUIRE(empty.exitCode == 1);
    REQUIRE(empty.out.empty());

    const auto allowed = RunSlp(
        {"query", "--tz", "UTC", "--template-dir", emptyTemplates, "--filter", "msg:missing", "--allow-empty", fixture}
    );
    REQUIRE(allowed.exitCode == 0);
}

TEST_CASE("slp query verbose keeps row bytes on stdout", "[cli][e2e][query]")
{
    const auto fixture = (FixturesDir() / "two_lines.jsonl").string();
    const auto emptyTemplates = (FixturesDir() / "empty_templates").string();
    const auto verbose = RunSlp(
        {"query", "--tz", "UTC", "--template-dir", emptyTemplates, "-v", "-t", "csv", "--columns", "msg", fixture}
    );
    INFO("stdout:\n" << verbose.out);
    INFO("stderr:\n" << verbose.err);
    REQUIRE(verbose.exitCode == 0);
    REQUIRE(verbose.out.contains("hello"));
    REQUIRE(!verbose.out.contains("stage=parse"));
    REQUIRE(verbose.err.contains("stage=parse"));
    REQUIRE(verbose.err.contains("stage=filter"));
}

TEST_CASE("slp query rejects a malformed --filter with a caret", "[cli][e2e][query]")
{
    const auto fixture = (FixturesDir() / "two_lines.jsonl").string();
    const auto emptyTemplates = (FixturesDir() / "empty_templates").string();
    const auto bad =
        RunSlp({"query", "--tz", "UTC", "--template-dir", emptyTemplates, "--filter", "level in [Warn", fixture});
    INFO("stderr:\n" << bad.err);
    REQUIRE(bad.exitCode == 2);
    REQUIRE(bad.err.contains("invalid --filter expression"));
    REQUIRE(bad.err.contains('^'));
}

TEST_CASE("slp query rejects a filter that cannot work", "[cli][e2e][query]")
{
    const auto fixture = (FixturesDir() / "two_lines.jsonl").string();
    const auto emptyTemplates = (FixturesDir() / "empty_templates").string();
    const auto run = [&](const char *filter) {
        return RunSlp({"query", "--tz", "UTC", "--template-dir", emptyTemplates, "--filter", filter, fixture});
    };

    const auto unknownColumn = run("nosuch:x");
    INFO("stderr:" << unknownColumn.err);
    CHECK(unknownColumn.exitCode == 2);
    CHECK(unknownColumn.err.find("unknown column 'nosuch'") != std::string::npos);

    const auto invalidRegex = run("level~/(/");
    INFO("stderr:" << invalidRegex.err);
    CHECK(invalidRegex.exitCode == 2);
    CHECK(invalidRegex.err.find("invalid pattern") != std::string::npos);
}

TEST_CASE("slp query --json-visible-only writes only the chosen columns", "[cli][e2e][query]")
{
    const auto fixture = (FixturesDir() / "two_lines.jsonl").string();
    const auto emptyTemplates = (FixturesDir() / "empty_templates").string();
    const auto result = RunSlp({
        "query",
        "--tz",
        "UTC",
        "--template-dir",
        emptyTemplates,
        "--json-visible-only",
        "--columns",
        "msg,level",
        "--limit",
        "1",
        fixture,
    });
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    CHECK(result.out == "{\"msg\":\"hello\",\"level\":\"info\"}\n");
}

TEST_CASE("slp query rejects an invalid --regex as a usage error", "[cli][e2e][query]")
{
    const auto fixture = (FixturesDir() / "two_lines.jsonl").string();
    const auto result = RunSlp({"query", "--regex", "^(?<a>unterminated", fixture});
    INFO("stderr:\n" << result.err);
    CHECK(result.exitCode == 2);
    CHECK(result.err.contains("--regex"));
    CHECK(result.out.empty());
}

TEST_CASE("slp query counts the lines that failed to parse", "[cli][e2e][query]")
{
    const auto fixture = (FixturesDir() / "partial_corrupt.jsonl").string();
    const auto emptyTemplates = (FixturesDir() / "empty_templates").string();
    const auto result = RunSlp({"query", "--tz", "UTC", "--template-dir", emptyTemplates, "--count", fixture});
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    CHECK(result.err.contains("1 line could not be parsed"));
}

TEST_CASE("slp query applies --limit to the rows that --last keeps", "[cli][e2e][query]")
{
    CHECK(NumbersFrom({"--last", "3"}) == "3\n4\n5\n");
    CHECK(NumbersFrom({"--last", "3", "--limit", "2"}) == "3\n4\n");
    CHECK(NumbersFrom({"--last", "3", "--limit", "9"}) == "3\n4\n5\n");
    CHECK(NumbersFrom({"--sort", "ts:desc", "--last", "3", "--limit", "2"}) == "3\n2\n");
    CHECK(NumbersFrom({"--offset", "1", "--limit", "2"}) == "2\n3\n");
}

TEST_CASE("slp query --count counts every match and ignores paging", "[cli][e2e][query]")
{
    CHECK(NumbersFrom({"--count", "--limit", "1"}) == "5\n");
    CHECK(NumbersFrom({"--count", "--last", "2"}) == "5\n");
    CHECK(NumbersFrom({"--count", "--offset", "9"}) == "5\n");
    CHECK(NumbersFrom({"--count", "--sort", "ts", "--limit", "0"}) == "5\n");
}

TEST_CASE("slp query takes a date and a time without seconds as a bound", "[cli][e2e][query]")
{
    CHECK(NumbersFrom({"--count", "--since", "2024-05-01"}) == "5\n");
    CHECK(NumbersFrom({"--count", "--since", "2024-05-01 14:00", "--until", "2024-05-02"}) == "5\n");
    CHECK(NumbersFrom({"--count", "--allow-empty", "--until", "2024-05-01"}) == "0\n");
}

TEST_CASE("slp query writes to the null device without replacing it", "[cli][e2e][query]")
{
#ifdef _WIN32
    const std::string device = "NUL";
#else
    const std::string device = "/dev/null";
#endif
    CHECK(NumbersFrom({"-o", device}).empty());
}

TEST_CASE("slp query writes the count to --output under the rules of any output", "[cli][e2e][query]")
{
    const auto output = ScratchRoot() / "count.txt";
    std::filesystem::remove(output);
    const std::vector<std::string> args = {
        "query",
        "--template-dir",
        EmptyTemplates(),
        "--count",
        "-o",
        output.string(),
        TwoLines(),
    };
    const auto written = RunSlp(args);
    INFO(written.err);
    CHECK(written.exitCode == 0);
    CHECK(written.out.empty());
    CHECK(ReadFile(output) == "2\n");

    const auto refused = RunSlp(args);
    CHECK(refused.exitCode == 5);
    CHECK(refused.err.contains("already exists"));
}

TEST_CASE("slp query writes the raw lines as a snapshot", "[cli][e2e][query]")
{
    const auto result =
        RunSlp({"query", "--template-dir", EmptyTemplates(), "-t", "snapshot", "--no-header", TwoLines()});
    CHECK(result.exitCode == 0);
    CHECK(result.out == ReadFile(TwoLines()));
    CHECK(result.err.contains("'--no-header' has no effect"));
}

TEST_CASE("slp query --strict exits 4 after it wrote the rows", "[cli][e2e][query]")
{
    const auto result =
        RunSlpWithStdin({"query", "--template-dir", EmptyTemplates(), "--strict", "-"}, "{\"a\":1}\n{ bad\n");
    CHECK(result.exitCode == 4);
    CHECK(result.out == "{\"a\":1}\n");
}

TEST_CASE("slp query names the columns there are when a flag names another one", "[cli][e2e][query]")
{
    const auto run = [](const std::vector<std::string> &flags, std::string_view rows) {
        std::vector<std::string> args = {"query", "--tz", "UTC", "--template-dir", EmptyTemplates()};
        args.insert(args.end(), flags.begin(), flags.end());
        args.emplace_back("-");
        return RunSlpWithStdin(args, rows);
    };
    const std::string rows = "{\"Level\":\"info\",\"msg\":\"a\"}\n";
    CHECK(
        run({"--columns", "nope"}, rows).err.contains("unresolvable column 'nope'; available columns are Level, msg.")
    );
    CHECK(run({"--sort", "nope:desc"}, rows).err.contains("unresolvable sort column 'nope'"));
    CHECK(run({"--since", "2024-01-01"}, rows).err.contains("need a time column; available columns are Level, msg."));

    // A name in another letter case still finds its column.
    const auto found = run({"--columns", "LEVEL", "--json-visible-only"}, rows);
    CHECK(found.exitCode == 0);
    CHECK(found.out == "{\"Level\":\"info\"}\n");
}

TEST_CASE("slp query refuses time bounds it cannot use", "[cli][e2e][query]")
{
    const auto run = [](const std::vector<std::string> &flags) {
        std::vector<std::string> args = {"query", "--tz", "UTC", "--template-dir", EmptyTemplates()};
        args.insert(args.end(), flags.begin(), flags.end());
        args.push_back(TwoLines());
        return RunSlp(args);
    };
    const auto never = run({"--until", "never"});
    CHECK(never.exitCode == 2);
    CHECK(never.err.contains("'--until' could not parse the time 'never'"));
    const auto reversed = run({"--since", "2025-01-01", "--until", "2024-01-01"});
    CHECK(reversed.exitCode == 2);
    CHECK(reversed.err.contains("must not be earlier"));
}
