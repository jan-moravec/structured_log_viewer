#include "slp_process.hpp"

#include <test_common/compress.hpp>

#include <catch2/catch_all.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#endif

using slp::test::CommandResult;
using slp::test::FixturesDir;
using slp::test::RunSlp;
using slp::test::RunSlpWithStdin;
using slp::test::ScratchRoot;

namespace
{

/** The arguments of one command, with the settings that keep the machine out of the result. */
[[nodiscard]] std::vector<std::string> Args(std::string command, const std::vector<std::string> &extra)
{
    std::vector<std::string> args = {
        std::move(command),
        "--tz",
        "UTC",
        "--template-dir",
        (FixturesDir() / "empty_templates").string(),
    };
    args.insert(args.end(), extra.begin(), extra.end());
    return args;
}

/** Writes a file into the scratch directory. The name is UTF-8. Returns its path as UTF-8. */
[[nodiscard]] std::string WriteLog(std::string_view name, std::string_view bytes)
{
    const std::filesystem::path path = ScratchRoot() / std::u8string(name.begin(), name.end());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    REQUIRE(output.good());
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

} // namespace

TEST_CASE("slp takes file names and filters with any character", "[cli][e2e][inputs]")
{
    // The first word is Czech and the second one Japanese, so no single-byte code page holds both.
    const std::string word = "\xC5\xBElu\xC5\xA5-\xE6\x97\xA5\xE6\x9C\xAC";
    const std::string path = WriteLog(
        "log-" + word + ".jsonl",
        R"({"level":"info","msg":")" + word + "\"}\n" + R"({"level":"error","msg":"plain"})" + "\n"
    );

    const CommandResult matched = RunSlp(Args("query", {"--count", "--filter", "msg:" + word, path}));
    INFO(matched.err);
    CHECK(matched.exitCode == 0);
    CHECK(matched.out == "1\n");

    const CommandResult missing = RunSlp(Args("query", {"--count", path + ".missing"}));
    CHECK(missing.exitCode == 3);
    CHECK(missing.err.contains(word));
}

TEST_CASE("slp waits for the first bytes of standard input before it picks a format", "[cli][e2e][inputs]")
{
    const std::string csv = "level,msg\ninfo,first\nerror,second\n";
    const auto delay = std::chrono::milliseconds(900);

    const CommandResult detected = RunSlpWithStdin(Args("query", {"--count", "-"}), csv, delay);
    INFO(detected.err);
    CHECK(detected.exitCode == 0);
    CHECK(detected.out == "2\n");

    const CommandResult pinned = RunSlpWithStdin(Args("query", {"--count", "-f", "csv", "-"}), csv, delay);
    INFO(pinned.err);
    CHECK(pinned.exitCode == 0);
    CHECK(pinned.out == "2\n");
}

TEST_CASE("slp treats a log without rows as an empty result, whatever the flags name", "[cli][e2e][inputs]")
{
    const std::string path = WriteLog("empty.log", "");
    const std::vector<std::vector<std::string>> flags = {
        {"--min-level", "error"},
        {"--since", "2024-01-01"},
        {"--sort", "ts:desc"},
        {"--columns", "ts,level"},
        {"--filter", "level:error"},
        {"-f", "json"},
    };
    for (const std::vector<std::string> &flag : flags)
    {
        std::vector<std::string> extra = flag;
        extra.push_back(path);
        const CommandResult result = RunSlp(Args("query", extra));
        INFO(flag.front());
        INFO(result.err);
        CHECK(result.exitCode == 1);
        CHECK(result.out.empty());
        CHECK(result.err.empty());
    }

    const CommandResult csv = RunSlp(Args("query", {"-t", "csv", path}));
    CHECK(csv.exitCode == 1);
    CHECK(csv.out.empty());

    const CommandResult badTime = RunSlp(Args("query", {"--since", "soon", path}));
    CHECK(badTime.exitCode == 2);

    for (const std::vector<std::string> &axis :
         {std::vector<std::string>{"--by", "level"}, {"--by", "time"}, {"--by", "column", "--column", "service"}})
    {
        std::vector<std::string> extra = axis;
        extra.push_back(path);
        const CommandResult result = RunSlp(Args("stats", extra));
        INFO(axis[1]);
        INFO(result.err);
        CHECK(result.exitCode == 0);
        CHECK(result.out.contains("0 row(s)"));
    }
}

TEST_CASE("slp reads the levels of a column that was not typed as a level", "[cli][e2e][inputs]")
{
    // One row is not enough to type the column, and in the second log other words stand among the levels.
    const std::string single = WriteLog("one_row.jsonl", "{\"level\":\"error\",\"msg\":\"a\"}\n");
    const std::string mixed = WriteLog(
        "mixed_words.jsonl",
        "{\"level\":\"info\",\"msg\":\"a\"}\n{\"level\":\"access\",\"msg\":\"b\"}\n"
        "{\"level\":\"audit\",\"msg\":\"c\"}\n{\"level\":\"ERR\",\"msg\":\"d\"}\n"
    );
    for (const std::string &path : {single, mixed})
    {
        INFO(path);
        const CommandResult count = RunSlp(Args("query", {"--count", "--min-level", "error", path}));
        INFO(count.err);
        CHECK(count.exitCode == 0);
        CHECK(count.out == "1\n");

        const CommandResult stats = RunSlp(Args("stats", {"--output-format", "csv", path}));
        CHECK(stats.exitCode == 0);
        CHECK(stats.out.contains("Error,1,"));
    }

    const std::string none = WriteLog("no_level.jsonl", "{\"s\":\"12\",\"msg\":\"a\"}\n{\"s\":\"13\",\"msg\":\"b\"}\n");
    const CommandResult refused = RunSlp(Args("query", {"--count", "--min-level", "error", none}));
    CHECK(refused.exitCode == 2);
    CHECK(refused.err.contains("needs a level column"));
}

TEST_CASE("slp refuses data that is not UTF-8 text and says what it holds", "[cli][e2e][inputs]")
{
    std::string utf16 = "\xFF\xFE";
    for (const char ch : std::string_view("{\"level\":\"info\"}\n"))
    {
        utf16.push_back(ch);
        utf16.push_back('\0');
    }
    const std::string utf16Path = WriteLog("powershell.jsonl", utf16);
    const std::string gzip = test_common::Compress(test_common::Codec::Gzip, "{\"level\":\"info\"}\n");
    const std::string gzipPath = WriteLog("followed.jsonl.gz", gzip);

    const CommandResult query = RunSlp(Args("query", {utf16Path}));
    CHECK(query.exitCode == 3);
    CHECK(query.err.contains("UTF-16"));

    const CommandResult tailUtf16 = RunSlp(Args("tail", {"--for", "20s", utf16Path}));
    CHECK(tailUtf16.exitCode == 3);
    CHECK(tailUtf16.err.contains("UTF-16"));

    const CommandResult piped = RunSlpWithStdin(Args("query", {"-"}), gzip);
    CHECK(piped.exitCode == 3);
    CHECK(piped.err.contains("gzip"));

    for (const std::string &data : {gzip, utf16})
    {
        const CommandResult pipedTail = RunSlpWithStdin(Args("tail", {"-"}), data);
        INFO(pipedTail.err);
        CHECK(pipedTail.exitCode == 3);
        CHECK(pipedTail.out.empty());
        CHECK(pipedTail.err.starts_with("slp tail: source '-': holds "));
    }

    const CommandResult tailGzip = RunSlp(Args("tail", {"--for", "20s", gzipPath}));
    CHECK(tailGzip.exitCode == 3);
    CHECK(tailGzip.err.contains("gzip"));

    // A query decompresses the same file.
    CHECK(RunSlp(Args("query", {"--count", gzipPath})).out == "1\n");
}

TEST_CASE("slp says when no parser recognizes a source", "[cli][e2e][inputs]")
{
    const std::string path = (FixturesDir() / "unparseable.txt").string();
    for (const char *command : {"query", "stats", "schema", "validate"})
    {
        const CommandResult result = RunSlp(Args(command, {path}));
        INFO(command);
        CHECK(result.err.contains("no parser recognizes source"));
        CHECK(result.exitCode != 2);
    }
    CHECK(RunSlp(Args("query", {(FixturesDir() / "two_lines.jsonl").string()})).err.empty());
}

TEST_CASE("slp says why it cannot open a source", "[cli][e2e][inputs]")
{
    const std::string directory = (ScratchRoot() / "a_directory").string();
    std::filesystem::create_directories(directory);
    const std::string gzip = WriteLog("corrupt.jsonl.gz", "\x1f\x8b\x08 not gzip after all");
    const std::string bundle = WriteLog("corrupt.slvbundle", "not a bundle");
    for (const auto &[path, reason] :
         {std::pair{directory, "is a directory"}, {gzip, "corrupt.jsonl.gz"}, {bundle, "bundle"}})
    {
        INFO(path);
        const CommandResult query = RunSlp(Args("query", {path}));
        INFO(query.err);
        CHECK(query.exitCode == 3);
        CHECK(query.out.empty());
        CHECK(query.err.contains(reason));
    }
    for (const char *command : {"stats", "schema", "validate", "query"})
    {
        const CommandResult missing = RunSlp(Args(command, {(ScratchRoot() / "no_such_file.log").string()}));
        INFO(command);
        CHECK(missing.exitCode == 3);
        CHECK(missing.err.contains("does not exist"));
    }
    const CommandResult tail = RunSlp(Args("tail", {"--for", "20s", directory}));
    CHECK(tail.exitCode == 3);
    CHECK(tail.err.contains("is a directory"));
}

#ifndef _WIN32
TEST_CASE("slp refuses a named pipe without reading from it", "[cli][e2e][inputs]")
{
    const std::string pipe = (ScratchRoot() / "named_pipe").string();
    std::filesystem::remove(pipe);
    REQUIRE(::mkfifo(pipe.c_str(), S_IRUSR | S_IWUSR) == 0);
    // No one writes to the pipe, so a command that opened it would wait for ever. A device behaves the same way.
    for (const std::string &source : {pipe, std::string("/dev/null")})
    {
        for (const char *command : {"query", "tail"})
        {
            const CommandResult result = RunSlp(Args(command, {source}));
            INFO(command << ' ' << result.err);
            CHECK(result.exitCode == 3);
            CHECK(result.out.empty());
            CHECK(result.err.contains("name the source -"));
        }
    }
}
#endif
