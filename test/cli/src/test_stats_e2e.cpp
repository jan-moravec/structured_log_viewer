#include "slp_process.hpp"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>

using slp::test::FixturesDir;
using slp::test::RequireGolden;
using slp::test::RunSlp;
using slp::test::RunSlpWithStdin;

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

} // namespace

TEST_CASE("golden: stats json by level for two_lines", "[cli][e2e][stats][golden]")
{
    const auto result =
        RunSlp({"stats", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--output-format", "json", TwoLines()});
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    RequireGolden("stats_two_lines_level.json", result.out);
}

TEST_CASE("slp stats text by level lists canonical counts", "[cli][e2e][stats]")
{
    const auto result = RunSlp({"stats", "--tz", "UTC", "--template-dir", EmptyTemplates(), TwoLines()});
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    REQUIRE(result.out.contains("source:"));
    REQUIRE(result.out.contains("Info"));
    REQUIRE(result.out.contains("Error"));
    REQUIRE(result.out.contains("total: 2"));
    CHECK(result.out.contains("span: 2024-01-01"));
}

TEST_CASE("slp stats by time reports buckets", "[cli][e2e][stats]")
{
    const auto result = RunSlp(
        {"stats", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--by", "time", "--bucket", "1s", TwoLines()}
    );
    INFO("stdout:\n" << result.out);
    REQUIRE(result.exitCode == 0);
    REQUIRE(result.out.contains("bucket:"));
    REQUIRE(result.out.contains("2024-01-01"));
}

TEST_CASE("slp stats by column reports top values", "[cli][e2e][stats]")
{
    const auto result = RunSlp(
        {"stats",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "--by",
         "column",
         "--column",
         "service",
         TwoLines()}
    );
    INFO("stdout:\n" << result.out);
    REQUIRE(result.exitCode == 0);
    REQUIRE(result.out.contains("cardinality: 1"));
    REQUIRE(result.out.contains("auth"));
    CHECK(result.out.contains("span: 2024-01-01"));
}

TEST_CASE("slp stats names the time span only when the rows have times", "[cli][e2e][stats]")
{
    struct Case
    {
        const char *rows;
        const char *span;
    };
    for (const Case &example : {
             Case{
                 .rows = "{\"level\":\"info\",\"msg\":\"a\"}\n{\"level\":\"error\",\"msg\":\"b\"}\n",
                 .span = "span: none (2 row(s))",
             },
             Case{
                 .rows = "{\"timestamp\":\"2024-01-01T00:00:05Z\",\"level\":\"info\",\"msg\":\"a\"}\n"
                         "{\"level\":\"info\",\"msg\":\"b\"}\n"
                         "{\"timestamp\":\"2024-01-01T00:00:01Z\",\"level\":\"error\",\"msg\":\"c\"}\n",
                 .span = "span: 2024-01-01 00:00:01.000 .. 2024-01-01 00:00:05.000 (3 row(s))",
             },
         })
    {
        const auto byLevel =
            RunSlpWithStdin({"stats", "--tz", "UTC", "--template-dir", EmptyTemplates(), "-"}, example.rows);
        INFO("stdout:\n" << byLevel.out);
        CHECK(byLevel.exitCode == 0);
        CHECK(byLevel.out.contains(example.span));

        const auto byColumn = RunSlpWithStdin(
            {"stats", "--by", "column", "--column", "msg", "--tz", "UTC", "--template-dir", EmptyTemplates(), "-"},
            example.rows
        );
        INFO("stdout:\n" << byColumn.out);
        CHECK(byColumn.exitCode == 0);
        CHECK(byColumn.out.contains(example.span));
    }
}

TEST_CASE("slp stats exits 1 when --filter matches nothing", "[cli][e2e][stats]")
{
    const auto result =
        RunSlp({"stats", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--filter", "msg:missing", TwoLines()});
    REQUIRE(result.exitCode == 1);
    REQUIRE(result.out.empty());
}

TEST_CASE("slp stats exits 0 on an empty source", "[cli][e2e][stats]")
{
    const auto fixture = (FixturesDir() / "unparseable.txt").string();
    const auto result = RunSlp({"stats", "--tz", "UTC", "--template-dir", EmptyTemplates(), fixture});
    INFO("stdout:\n" << result.out);
    REQUIRE(result.exitCode == 0);
    REQUIRE(result.out.contains("total: 0"));
}

TEST_CASE("slp stats resolves Apache error module:level tags", "[cli][e2e][stats]")
{
    const auto fixture = (FixturesDir() / "apache_error.log").string();
    const auto result =
        RunSlp({"stats", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--output-format", "json", fixture});
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    CHECK(result.out.contains("\"unresolvableLevelCount\": 0,"));
    CHECK(result.out.contains("\"level\": \"Warn\""));
    CHECK(result.out.contains("\"level\": \"Error\""));
    CHECK(result.out.contains("\"level\": \"Info\""));
}

TEST_CASE("slp query --min-level filters Apache error lines", "[cli][e2e][query]")
{
    const auto fixture = (FixturesDir() / "apache_error.log").string();
    const auto result = RunSlp(
        {"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--min-level", "error", "--count", fixture}
    );
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    CHECK(result.out == "2\n");
}

TEST_CASE("slp stats and slp schema report the lines that failed to parse", "[cli][e2e][stats]")
{
    const std::string rows = "{\"level\":\"info\"}\n{ not json\n{\"level\":\"error\"}\n";
    for (const char *command : {"stats", "schema"})
    {
        const auto result = RunSlpWithStdin({command, "--tz", "UTC", "--template-dir", EmptyTemplates(), "-"}, rows);
        INFO(command);
        CHECK(result.exitCode == 0);
        CHECK(result.err.contains("1 line could not be parsed (use --verbose to list)"));

        const auto verbose =
            RunSlpWithStdin({command, "-v", "--tz", "UTC", "--template-dir", EmptyTemplates(), "-"}, rows);
        CHECK(verbose.err.contains("1 line could not be parsed."));
    }
}

TEST_CASE("slp stats exits 1 when any row flag matches nothing", "[cli][e2e][stats]")
{
    for (const auto &[flag, value] :
         {std::pair{"--since", "2199-01-01"}, std::pair{"--min-level", "fatal"}, std::pair{"--filter", "msg:nothing"}})
    {
        const auto result =
            RunSlp({"stats", "--tz", "UTC", "--template-dir", EmptyTemplates(), flag, value, TwoLines()});
        INFO(flag);
        INFO(result.err);
        CHECK(result.exitCode == 1);
        CHECK(result.out.empty());
    }
}

TEST_CASE("slp stats keeps a value with line breaks on one line", "[cli][e2e][stats]")
{
    const auto result = RunSlpWithStdin(
        {"stats", "--by", "column", "--column", "msg", "--tz", "UTC", "--template-dir", EmptyTemplates(), "-"},
        "{\"msg\":\"first\\nsecond\"}\n"
    );
    CHECK(result.exitCode == 0);
    CHECK(result.out.contains("first\\nsecond  1"));
}

TEST_CASE("slp stats says when a bucket width does not fit the time range", "[cli][e2e][stats]")
{
    const auto result = RunSlpWithStdin(
        {"stats", "--by", "time", "--bucket", "1s", "--tz", "UTC", "--template-dir", EmptyTemplates(), "-"},
        "{\"ts\":\"1990-01-01T00:00:00Z\"}\n{\"ts\":\"2024-01-01T00:00:00Z\"}\n"
    );
    INFO(result.err);
    CHECK(result.exitCode == 0);
    CHECK(result.err.contains("too many buckets"));
}
