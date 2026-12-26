#include "slp_process.hpp"

#include <test_common/temp_dir.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

using slp::test::ChildInput;
using slp::test::CommandResult;
using slp::test::FixturesDir;
using slp::test::RunSlp;
using slp::test::RunSlpIntoClosedPipe;
using slp::test::SlpChild;

namespace
{

constexpr auto LONG_WAIT = std::chrono::milliseconds(30000);

[[nodiscard]] std::string EmptyTemplates()
{
    return (FixturesDir() / "empty_templates").string();
}

[[nodiscard]] std::string TwoLines()
{
    return (FixturesDir() / "two_lines.jsonl").string();
}

} // namespace

TEST_CASE("slp prints help and its version to stdout and exits 0", "[cli][e2e][process]")
{
    const CommandResult help = RunSlp({"--help"});
    CHECK(help.exitCode == 0);
    CHECK(help.out.contains("Exit codes:"));
    CHECK(help.err.empty());

    const CommandResult command = RunSlp({"tail", "--help"});
    CHECK(command.exitCode == 0);
    CHECK(command.out.contains("--retention"));

    const CommandResult version = RunSlp({"--version"});
    CHECK(version.exitCode == 0);
    CHECK(version.out.starts_with("slp "));
    CHECK(version.out.contains("loglib"));

    const CommandResult formats = RunSlp({"formats", "--template-dir", EmptyTemplates()});
    CHECK(formats.exitCode == 0);
    CHECK(formats.out.contains("Built-in regex templates"));
}

TEST_CASE("slp without a command or a source is a usage error", "[cli][e2e][process]")
{
    const CommandResult nothing = RunSlp({});
    CHECK(nothing.exitCode == 2);
    CHECK(nothing.out.contains("query"));

    for (const char *command : {"query", "stats", "schema", "validate", "tail"})
    {
        INFO(command);
        const CommandResult result = RunSlp({command, "--template-dir", EmptyTemplates()});
        CHECK(result.exitCode == 2);
        CHECK(result.out.empty());
        CHECK(result.err.contains("source"));
    }
}

TEST_CASE("slp refuses a time zone it does not know", "[cli][e2e][process]")
{
    if (!std::filesystem::is_directory(slp::test::SlpBinary().parent_path() / "tzdata"))
    {
        SKIP("tzdata is not staged next to slp");
    }
    const CommandResult result = RunSlp({"query", "--tz", "Not/ARealZone", TwoLines()});
    INFO(result.err);
    CHECK(result.exitCode == 2);
    CHECK(result.err.contains("Not/ARealZone"));
    CHECK(result.out.empty());
}

TEST_CASE("slp ends quietly with exit 0 when the reader of its output is gone", "[cli][e2e][process]")
{
    for (const char *command : {"query", "stats", "schema", "validate"})
    {
        INFO(command);
        const CommandResult result =
            RunSlpIntoClosedPipe({command, "--tz", "UTC", "--template-dir", EmptyTemplates(), TwoLines()});
        INFO(result.err);
        CHECK(result.exitCode == 0);
        CHECK(result.err.empty());
    }
}

TEST_CASE("slp query exits 130 when it is interrupted while it reads", "[cli][e2e][process]")
{
    const test_common::TempDir dir("interrupt");
    const auto log = dir.Path() / "slp.log";
    SlpChild child(
        {"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--log-file", log.string(), "-"},
        ChildInput::KeptOpen
    );
    // slp creates the log file after it installs the signal handler.
    REQUIRE(test_common::WaitUntil([&] { return std::filesystem::exists(log); }, LONG_WAIT));
    if (!child.Interrupt())
    {
        SKIP("this platform cannot deliver SIGINT to one child");
    }
    const auto exitCode = child.Wait(LONG_WAIT);
    REQUIRE(exitCode.has_value());
    CHECK(*exitCode == 130);
    CHECK(child.Out().empty());
    CHECK(child.Err().empty());
}

TEST_CASE("slp loads with a thread count that the thread pool cannot take", "[cli][e2e][process]")
{
    for (const char *command : {"query", "bundle"})
    {
        INFO(command);
        std::vector<std::string> args = {command, "--tz", "UTC", "--template-dir", EmptyTemplates()};
        args.insert(args.end(), {"--threads", "100000", TwoLines()});
        if (std::string_view(command) == "bundle")
        {
            args.insert(args.end(), {"-o", (slp::test::ScratchRoot() / "threads.slvbundle").string()});
        }
        const CommandResult result = RunSlp(args);
        INFO(result.err);
        CHECK(result.exitCode == 0);
    }
}
