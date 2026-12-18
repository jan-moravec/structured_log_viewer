#include "slp_process.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using slp::test::FixturesDir;
using slp::test::RunSlp;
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

[[nodiscard]] std::string ReadAll(const std::filesystem::path &path)
{
    std::ostringstream text;
    text << std::ifstream(path, std::ios::binary).rdbuf();
    return text.str();
}

[[nodiscard]] std::string LineWith(const std::string &text, std::string_view needle)
{
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);)
    {
        if (line.contains(needle))
        {
            return line;
        }
    }
    return {};
}

} // namespace

TEST_CASE("slp --log-file writes loglib's diagnostics", "[cli][e2e][logging]")
{
    const std::filesystem::path log = ScratchRoot() / "diagnostics.log";
    std::filesystem::remove(log);
    const auto result =
        RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--log-file", log.string(), TwoLines()});
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);

    const std::string text = ReadAll(log);
    INFO("log:\n" << text);
    const std::string line = LineWith(text, "\"file parse finished\"");
    REQUIRE_FALSE(line.empty());
    CHECK(line.contains(R"("logger":"loglib")"));
    CHECK(line.contains(R"("command":"query")"));
    CHECK(line.contains(R"("input":)"));
    CHECK(line.contains("two_lines.jsonl"));
    CHECK(line.contains(R"("rows":2)"));
    CHECK(line.contains(R"("source":{)"));
    CHECK(LineWith(text, "\"file parse started\"").empty());

    const std::string started = LineWith(text, "\"command started\"");
    REQUIRE_FALSE(started.empty());
    CHECK(started.contains(R"("logger":"slp")"));
    CHECK(started.contains(R"("command":"query")"));
    CHECK(started.contains(R"("version":)"));
    const std::string finished = LineWith(text, "\"command finished\"");
    REQUIRE_FALSE(finished.empty());
    CHECK(finished.contains(R"("exit_code":0)"));
}

TEST_CASE("slp --log-level debug adds the debug lines", "[cli][e2e][logging]")
{
    const std::filesystem::path log = ScratchRoot() / "diagnostics-debug.log";
    std::filesystem::remove(log);
    const auto result = RunSlp({
        "query",
        "--tz",
        "UTC",
        "--template-dir",
        EmptyTemplates(),
        "--log-file",
        log.string(),
        "--log-level",
        "debug",
        TwoLines(),
    });
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    CHECK_FALSE(LineWith(ReadAll(log), "\"file parse started\"").empty());
}

TEST_CASE("slp logs how a failing command ended", "[cli][e2e][logging]")
{
    const std::filesystem::path log = ScratchRoot() / "diagnostics-failure.log";
    std::filesystem::remove(log);
    const auto result = RunSlp({
        "query",
        "--tz",
        "UTC",
        "--template-dir",
        EmptyTemplates(),
        "--log-file",
        log.string(),
        (ScratchRoot() / "no-such-file.jsonl").string(),
    });
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode != 0);

    const std::string finished = LineWith(ReadAll(log), "\"command finished\"");
    REQUIRE_FALSE(finished.empty());
    CHECK(finished.contains(R"("exit_code":)" + std::to_string(result.exitCode)));
}

TEST_CASE("slp --log-level without --log-file is a usage error", "[cli][e2e][logging]")
{
    const auto result = RunSlp({"query", "--log-level", "debug", TwoLines()});
    INFO("stderr:\n" << result.err);
    CHECK(result.exitCode == 2);
    CHECK(result.err.contains("--log-file"));
}

TEST_CASE("slp exits 5 when the log file cannot be opened", "[cli][e2e][logging]")
{
    // A directory cannot be opened as a file.
    const auto result = RunSlp(
        {"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--log-file", ScratchRoot().string(), TwoLines()}
    );
    INFO("stderr:\n" << result.err);
    CHECK(result.exitCode == 5);
    CHECK(result.out.empty());
    CHECK(result.err.contains("could not open log file"));
}
