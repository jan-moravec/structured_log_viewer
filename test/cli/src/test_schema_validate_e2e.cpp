#include "slp_process.hpp"

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

using slp::test::FixturesDir;
using slp::test::RequireGolden;
using slp::test::RunSlp;
using slp::test::RunSlpWithStdin;
using slp::test::ScratchRoot;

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

/// Writes @p lineCount generated records through @p format, each ending in a newline.
[[nodiscard]] std::string WriteGenerated(
    const test_common::LogFormat &format, std::size_t lineCount, const std::string &fileName
)
{
    const auto path = ScratchRoot() / fileName;
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    REQUIRE(static_cast<bool>(output));
    for (const auto &record : test_common::GenerateRandomLogRecords(lineCount, 0xA11CE))
    {
        output << format.writeLine(record) << '\n';
    }
    REQUIRE(static_cast<bool>(output));
    return path.string();
}

} // namespace

TEST_CASE("slp schema text lists columns for a clean file", "[cli][e2e][schema]")
{
    const auto result = RunSlp({"schema", "--tz", "UTC", "--template-dir", EmptyTemplates(), TwoLines()});
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    REQUIRE(result.out.contains("header"));
    REQUIRE(result.out.contains("ts"));
    REQUIRE(result.out.contains("level"));
}

TEST_CASE("slp treats a null level as a missing one", "[cli][e2e][schema]")
{
    // An empty logfmt value is a null too.
    const std::string extension = GENERATE("jsonl", "log");
    CAPTURE(extension);
    const auto path = ScratchRoot() / ("optional_level." + extension);
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        REQUIRE(static_cast<bool>(output));
        for (int row = 0; row < 60; ++row)
        {
            const bool hasLevel = row % 10 != 0;
            const std::string level = row % 2 == 0 ? "info" : "error";
            if (extension == "log")
            {
                output << std::format("seq={} level={}\n", row, hasLevel ? level : "");
            }
            else
            {
                output << std::format(R"({{"seq":{},"level":{}}})", row, hasLevel ? '"' + level + '"' : "null") << '\n';
            }
        }
        REQUIRE(static_cast<bool>(output));
    }

    const auto result = RunSlp(
        {"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--min-level", "error", "--count", path.string()}
    );
    INFO("stderr:\n" << result.err);
    CHECK(result.exitCode == 0);
    CHECK(result.out.starts_with("30"));
}

TEST_CASE("golden: schema json for two_lines", "[cli][e2e][schema][golden]")
{
    const auto result = RunSlp(
        {"schema",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "--output-format",
         "json",
         "--sample",
         "2",
         TwoLines()}
    );
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    RequireGolden("schema_two_lines.json", result.out);
}

TEST_CASE("slp validate reports clean parse health", "[cli][e2e][validate]")
{
    const auto result = RunSlp({"validate", "--tz", "UTC", "--template-dir", EmptyTemplates(), TwoLines()});
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    REQUIRE(result.out.contains("format: json"));
    REQUIRE(result.out.contains("errors: 0"));
}

TEST_CASE("golden: validate json for two_lines", "[cli][e2e][validate][golden]")
{
    const auto result =
        RunSlp({"validate", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--output-format", "json", TwoLines()});
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    RequireGolden("validate_two_lines.json", result.out);
}

TEST_CASE("slp validate exits 4 on partial corruption", "[cli][e2e][validate]")
{
    const auto fixture = (FixturesDir() / "partial_corrupt.jsonl").string();
    const auto result = RunSlp({"validate", "--tz", "UTC", "--template-dir", EmptyTemplates(), fixture});
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 4);
    REQUIRE(result.out.contains("errors: 1"));
    REQUIRE(result.out.contains("Error on line 2:"));

    const auto allowed =
        RunSlp({"validate", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--max-error-rate", "50", fixture});
    INFO("stdout:\n" << allowed.out);
    REQUIRE(allowed.exitCode == 0);
}

TEST_CASE("slp schema exits 3 on a wholly unparseable file", "[cli][e2e][schema]")
{
    const auto fixture = (FixturesDir() / "unparseable.txt").string();
    const auto result = RunSlp({"schema", "--tz", "UTC", "--template-dir", EmptyTemplates(), fixture});
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 3);
}

TEST_CASE("slp validate exits 4 on a wholly unparseable file", "[cli][e2e][validate]")
{
    const auto fixture = (FixturesDir() / "unparseable.txt").string();
    const auto result = RunSlp({"validate", "--tz", "UTC", "--template-dir", EmptyTemplates(), fixture});
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 4);
    REQUIRE(result.out.contains("errors:"));
}

TEST_CASE("slp validate counts physical lines without the trailing newline", "[cli][e2e][validate]")
{
    constexpr std::size_t LINE_COUNT = 1000;
    const auto json = WriteGenerated(test_common::JsonLines(), LINE_COUNT, "generated.jsonl");
    const auto syslog = WriteGenerated(test_common::SyslogRfc3164Format(), LINE_COUNT, "generated_syslog.log");

    for (const auto &path : {json, syslog})
    {
        const auto result =
            RunSlp({"validate", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--output-format", "json", path});
        INFO("path: " << path);
        INFO("stdout:\n" << result.out);
        INFO("stderr:\n" << result.err);
        REQUIRE(result.exitCode == 0);
        CHECK(result.out.contains(std::format("\"linesConsumed\": {},", LINE_COUNT)));
    }
}

namespace
{

/// Runs slp validate on @p bytes once as a file and once as standard input, and returns both JSON reports.
struct LineCountRuns
{
    slp::test::CommandResult file;
    slp::test::CommandResult stdinRun;
};

[[nodiscard]] LineCountRuns ValidateFileAndStdin(const std::string &fileName, const std::string &bytes)
{
    const auto path = ScratchRoot() / fileName;
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        REQUIRE(static_cast<bool>(output));
        output << bytes;
    }
    const std::vector<std::string> common = {
        "validate",
        "--tz",
        "UTC",
        "--template-dir",
        EmptyTemplates(),
        "--output-format",
        "json",
        "--format",
        "auto",
    };
    auto fileArgs = common;
    fileArgs.push_back(path.string());
    auto stdinArgs = common;
    stdinArgs.emplace_back("-");
    return {.file = RunSlp(fileArgs), .stdinRun = slp::test::RunSlpWithStdin(stdinArgs, bytes)};
}

void CheckSameLineCount(const std::string &fileName, const std::string &bytes, std::size_t expectedLines)
{
    const auto runs = ValidateFileAndStdin(fileName, bytes);
    const std::string expected = std::format("\"linesConsumed\": {},", expectedLines);
    INFO("file stdout:\n" << runs.file.out << "\nfile stderr:\n" << runs.file.err);
    INFO("stdin stdout:\n" << runs.stdinRun.out << "\nstdin stderr:\n" << runs.stdinRun.err);
    CHECK(runs.file.out.contains(expected));
    CHECK(runs.stdinRun.out.contains(expected));
}

} // namespace

TEST_CASE("slp validate counts the same lines for a file and for standard input", "[cli][e2e][validate]")
{
    SECTION("three JSON lines")
    {
        CheckSameLineCount("lines3.jsonl", "{\"a\":1}\n{\"a\":2}\n{\"a\":3}\n", 3);
    }
    SECTION("logfmt records that span five physical lines")
    {
        CheckSameLineCount(
            "lines5.log",
            "level=info msg=first\n  continued line\nlevel=info msg=second\n  more\nlevel=info msg=third\n",
            5
        );
    }
    SECTION("no final newline")
    {
        CheckSameLineCount("lines2.jsonl", "{\"a\":1}\n{\"a\":2}", 2);
    }
    SECTION("trailing blank lines")
    {
        CheckSameLineCount("lines3blank.jsonl", "{\"a\":1}\n\n\n", 3);
    }
    SECTION("a bad line counts as a line")
    {
        CheckSameLineCount("lines3bad.jsonl", "{\"a\":1}\nnot json\n{\"a\":3}\n", 3);
    }
}

TEST_CASE("slp schema names the type of every column", "[cli][e2e][schema]")
{
    const auto result = RunSlpWithStdin(
        {"schema", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--sample", "1", "-"},
        "{\"s\":\"x1\",\"b\":true,\"i\":1,\"f\":1.5,\"n\":1,\"ts\":\"2024-01-01T00:00:00Z\"}\n"
        "{\"s\":\"x2\",\"b\":false,\"i\":2,\"f\":2.5,\"n\":2.5,\"ts\":\"2024-01-01T00:00:01Z\"}\n"
        "{\"s\":\"x3\"}\n"
    );
    INFO(result.out);
    CHECK(result.exitCode == 0);
    for (const char *type : {"string", "boolean", "integer", "floating", "number", "time"})
    {
        INFO(type);
        CHECK(result.out.contains(std::string("  ") + type + " "));
    }
    CHECK(result.out.contains("x1"));
    CHECK_FALSE(result.out.contains("true, false"));
}

TEST_CASE("slp validate text lists errors up to --max-errors", "[cli][e2e][validate]")
{
    const std::string rows = "{\"a\":1}\n{ bad\n{ worse\n{ worst\n";
    const auto some = RunSlpWithStdin({"validate", "--template-dir", EmptyTemplates(), "--max-errors", "1", "-"}, rows);
    INFO(some.out);
    CHECK(some.exitCode == 4);
    CHECK(some.out.contains("errors: 3\nerrorRatePercent: 75\n"));
    CHECK(some.out.contains("... 2 more error(s) omitted\n"));

    const auto allowed =
        RunSlpWithStdin({"validate", "--template-dir", EmptyTemplates(), "--max-error-rate", "75", "-"}, rows);
    CHECK(allowed.exitCode == 0);
    CHECK_FALSE(allowed.out.contains("omitted"));
}
