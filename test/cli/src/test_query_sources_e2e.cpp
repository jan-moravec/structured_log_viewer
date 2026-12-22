#include "slp_process.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/table/log_table.hpp>
#include <test_common/compress.hpp>
#include <test_common/temp_dir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

using slp::test::FixturesDir;
using slp::test::RunSlp;
using slp::test::RunSlpWithStdin;
using slp::test::ScratchRoot;

namespace
{

[[nodiscard]] std::string EmptyTemplates()
{
    return (FixturesDir() / "empty_templates").string();
}

[[nodiscard]] std::string TwoLinesPath()
{
    return (FixturesDir() / "two_lines.jsonl").string();
}

[[nodiscard]] std::string TwoLinesBytes()
{
    return test_common::ReadFile(FixturesDir() / "two_lines.jsonl");
}

void ExpectTwoLinesCount(const slp::test::CommandResult &result)
{
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    REQUIRE(result.out == "2\n");
}

[[nodiscard]] loglib::LogTable ParseFixtureTable()
{
    loglib::LoadResult loaded = loglib::LoadFile(FixturesDir() / "two_lines.jsonl");
    REQUIRE(loaded.errors.empty());
    return std::move(loaded.table);
}

} // namespace

TEST_CASE("slp query reads a plain JSONL file", "[cli][e2e][sources]")
{
    const auto result = RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--count", TwoLinesPath()});
    ExpectTwoLinesCount(result);
}

TEST_CASE("slp query reads compressed JSONL codecs", "[cli][e2e][sources]")
{
    const std::string plain = TwoLinesBytes();
    const auto root = ScratchRoot();

    struct Case
    {
        const char *suffix;
        test_common::Codec codec;
    };
    const Case cases[] = {
        {.suffix = ".jsonl.gz", .codec = test_common::Codec::Gzip},
        {.suffix = ".jsonl.bz2", .codec = test_common::Codec::Bzip2},
        {.suffix = ".jsonl.xz", .codec = test_common::Codec::Xz},
        {.suffix = ".jsonl.zst", .codec = test_common::Codec::Zstd},
    };

    for (const Case &entry : cases)
    {
        INFO("codec " << entry.suffix);
        const auto path = root / (std::string("two_lines") + entry.suffix);
        test_common::WriteFile(path, test_common::Compress(entry.codec, plain));
        const auto result =
            RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--count", path.string()});
        ExpectTwoLinesCount(result);
    }
}

TEST_CASE("slp query concatenates multiple files in caller order", "[cli][e2e][sources]")
{
    const auto root = ScratchRoot();
    const auto first = root / "multi_a.jsonl";
    const auto second = root / "multi_b.jsonl";
    test_common::WriteFile(first, std::string(R"({"ts":"2024-01-01T00:00:00Z","level":"info","msg":"first"})") + "\n");
    test_common::WriteFile(
        second, std::string(R"({"ts":"2024-01-01T00:00:01Z","level":"info","msg":"second"})") + "\n"
    );

    const auto result = RunSlp(
        {"query",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "-t",
         "csv",
         "--columns",
         "msg",
         "--no-header",
         first.string(),
         second.string()}
    );
    INFO("stdout:\n" << result.out);
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 0);
    REQUIRE(result.out == "first\nsecond\n");
}

TEST_CASE("slp query expands rotated siblings oldest-first", "[cli][e2e][sources]")
{
    const auto root = ScratchRoot() / "rotation";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root, ec);

    test_common::WriteFile(
        root / "app.log.2", std::string(R"({"ts":"2024-01-01T00:00:00Z","level":"info","msg":"oldest"})") + "\n"
    );
    test_common::WriteFile(
        root / "app.log.1", std::string(R"({"ts":"2024-01-01T00:00:01Z","level":"info","msg":"middle"})") + "\n"
    );
    test_common::WriteFile(
        root / "app.log", std::string(R"({"ts":"2024-01-01T00:00:02Z","level":"info","msg":"newest"})") + "\n"
    );

    const auto expanded = RunSlp(
        {"query",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "-v",
         "-t",
         "csv",
         "--columns",
         "msg",
         "--no-header",
         (root / "app.log").string()}
    );
    INFO("stdout:\n" << expanded.out);
    INFO("stderr:\n" << expanded.err);
    REQUIRE(expanded.exitCode == 0);
    REQUIRE(expanded.out == "oldest\nmiddle\nnewest\n");
    REQUIRE(expanded.err.contains("app.log.2"));
    REQUIRE(expanded.err.contains("rotated sibling"));

    const auto disabled = RunSlp(
        {"query",
         "--tz",
         "UTC",
         "--template-dir",
         EmptyTemplates(),
         "--no-rotation-history",
         "-t",
         "csv",
         "--columns",
         "msg",
         "--no-header",
         (root / "app.log").string()}
    );
    REQUIRE(disabled.exitCode == 0);
    REQUIRE(disabled.out == "newest\n");
}

TEST_CASE("slp query reads stdin", "[cli][e2e][sources]")
{
    const auto result =
        RunSlpWithStdin({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--count", "-"}, TwoLinesBytes());
    ExpectTwoLinesCount(result);
}

TEST_CASE("slp query reads a session bundle", "[cli][e2e][sources]")
{
    const auto bundlePath = ScratchRoot() / "two_lines.slvbundle";
    {
        loglib::LogTable table = ParseFixtureTable();
        loglib::WriteSessionBundle(table, loglib::LogConfiguration{.columns = table.Layout().Columns()}, bundlePath);
    }

    const auto result =
        RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), "--count", bundlePath.string()});
    ExpectTwoLinesCount(result);
}

TEST_CASE("slp query maps missing paths to exit 3", "[cli][e2e][sources]")
{
    const auto missing = (ScratchRoot() / "does-not-exist.jsonl").string();
    const auto result = RunSlp({"query", "--tz", "UTC", "--template-dir", EmptyTemplates(), missing});
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 3);
    REQUIRE(result.err.contains("does-not-exist.jsonl"));
}

TEST_CASE("slp query rejects network sources outside tail", "[cli][e2e][sources]")
{
    const auto result = RunSlp({"query", "tcp://127.0.0.1:514"});
    INFO("stderr:\n" << result.err);
    REQUIRE(result.exitCode == 2);
    REQUIRE(result.err.contains("slp tail"));
}
