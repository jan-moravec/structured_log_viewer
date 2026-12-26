#include "no_color_unset.hpp"
#include "slp_process.hpp"

#include <catch2/catch_all.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

using slp::test::CommandResult;
using slp::test::FixturesDir;
using slp::test::NoColorUnset;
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

/** Runs slp stats on rows given through standard input. */
[[nodiscard]] CommandResult Stats(const std::vector<std::string> &extra, std::string_view rows)
{
    std::vector<std::string> args = {"stats", "--tz", "UTC", "--template-dir", EmptyTemplates()};
    args.insert(args.end(), extra.begin(), extra.end());
    args.emplace_back("-");
    return RunSlpWithStdin(args, rows);
}

constexpr std::string_view THREE_ROWS = "{\"ts\":\"2024-01-01T00:00:00Z\",\"level\":\"info\",\"svc\":\"db\"}\n"
                                        "{\"ts\":\"2024-01-01T00:00:01Z\",\"level\":\"error\",\"svc\":\"a,b\"}\n"
                                        "{\"ts\":\"2024-01-01T02:00:00Z\",\"level\":\"info\",\"svc\":\"db\"}\n";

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

TEST_CASE("slp stats by time writes one csv or json entry per bucket", "[cli][e2e][stats]")
{
    const CommandResult csv = Stats({"--by", "time", "--bucket", "1h", "--output-format", "csv"}, THREE_ROWS);
    INFO(csv.err);
    CHECK(csv.exitCode == 0);
    CHECK(
        csv.out == "by,time\nrowCount,3\nbucketWidthMicros,3600000000\n"
                   "bucketStartMicros,bucketWidthMicros,bucketStartLocal,total\n"
                   "1704067200000000,3600000000,2024-01-01 00:00:00.000,2\n"
                   "1704074400000000,3600000000,2024-01-01 02:00:00.000,1\n"
    );

    const CommandResult json = Stats({"--by", "time", "--bucket", "1h", "--output-format", "json"}, THREE_ROWS);
    CHECK(json.exitCode == 0);
    CHECK(json.out.contains("\"by\": \"time\""));
    CHECK(json.out.contains("\"bucketWidthMicros\": 3600000000"));
    CHECK(json.out.contains("\"bucketStartMicros\": 1704074400000000"));
}

TEST_CASE("slp stats by column writes the most frequent values as csv or json", "[cli][e2e][stats]")
{
    const std::vector<std::string> axis = {"--by", "column", "--column", "svc"};
    std::vector<std::string> args = axis;
    args.insert(args.end(), {"--output-format", "csv"});
    const CommandResult csv = Stats(args, THREE_ROWS);
    INFO(csv.err);
    CHECK(csv.exitCode == 0);
    CHECK(
        csv.out == "by,column\nrowCount,3\ncolumn,svc\ncardinality,2\nvalue,count,percent\n"
                   "db,2,66.7\n\"a,b\",1,33.3\n"
    );

    args = axis;
    args.insert(args.end(), {"--output-format", "json", "--top", "1"});
    const CommandResult json = Stats(args, THREE_ROWS);
    CHECK(json.exitCode == 0);
    CHECK(json.out.contains("\"cardinality\": 2"));
    CHECK(json.out.contains("\"value\": \"db\""));
    CHECK_FALSE(json.out.contains("a,b"));
}

TEST_CASE("slp stats picks a bucket width that keeps to the bucket budget", "[cli][e2e][stats]")
{
    // The rows span two hours: 60 buckets of text need 10 minutes, 500 of csv need 1 minute, and 2 need a day.
    const CommandResult text = Stats({"--by", "time"}, THREE_ROWS);
    CHECK(text.exitCode == 0);
    CHECK(text.out.contains("(600000000 us)"));
    CHECK(Stats({"--by", "time", "--output-format", "csv"}, THREE_ROWS).out.contains("bucketWidthMicros,60000000\n"));
    CHECK(Stats({"--by", "time", "--max-buckets", "2"}, THREE_ROWS).out.contains("(86400000000 us)"));
}

TEST_CASE("slp stats colors levels and bars only when asked to", "[cli][e2e][stats]")
{
    const NoColorUnset noColor;
    const std::string rows = "{\"ts\":\"2024-01-01T00:00:00Z\",\"level\":\"trace\"}\n"
                             "{\"ts\":\"2024-01-01T00:00:00Z\",\"level\":\"debug\"}\n"
                             "{\"ts\":\"2024-01-01T00:00:00Z\",\"level\":\"fatal\"}\n"
                             "{\"ts\":\"2024-01-01T00:00:00Z\"}\n{\"level\":\"fatal\"}\n";
    const CommandResult level = Stats({"--color", "always"}, rows);
    INFO(level.out);
    CHECK(level.exitCode == 0);
    CHECK(level.out.contains("\033[2mTrace\033[0m"));
    CHECK(level.out.contains("\033[36mDebug\033[0m"));
    CHECK(level.out.contains("\033[1;35mFatal\033[0m"));
    CHECK(level.out.contains("\nUnknown"));
    CHECK(level.out.contains("unresolvable: 1"));

    // A bar has the color of the most severe level in its bucket. The row without a time is in no bucket.
    const CommandResult time = Stats({"--color", "always", "--by", "time", "--bucket", "1s"}, rows);
    INFO(time.out);
    CHECK(time.out.contains("2024-01-01 00:00:00.000  4      \033[1;35m#"));

    CHECK_FALSE(Stats({}, rows).out.contains('\033'));
}

TEST_CASE("slp stats refuses an axis that the source does not have", "[cli][e2e][stats]")
{
    const std::string rows = "{\"msg\":\"a\"}\n";
    const CommandResult time = Stats({"--by", "time"}, rows);
    CHECK(time.exitCode == 2);
    CHECK(time.err.contains("no time column"));

    const CommandResult column = Stats({"--by", "column", "--column", "nope"}, rows);
    CHECK(column.exitCode == 2);
    CHECK(column.err.contains("unresolvable column 'nope'; available columns are msg."));

    const CommandResult filter = Stats({"--filter", "nope:1"}, rows);
    CHECK(filter.exitCode == 2);
    CHECK(filter.err.contains("nope"));

    const CommandResult syntax = Stats({"--filter", "msg:("}, rows);
    CHECK(syntax.exitCode == 2);
    CHECK(syntax.err.contains("invalid --filter expression"));
}
