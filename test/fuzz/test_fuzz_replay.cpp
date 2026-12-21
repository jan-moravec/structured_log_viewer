// Replays the saved fuzz inputs. Each case runs one target over every file in its corpus folder and its regression
// folder, so the inputs that once found a bug keep running on every platform and compiler.

#include "fuzz_targets.hpp"

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{

namespace fs = std::filesystem;

/** The files of one folder, sorted, without placeholders such as .gitkeep. A missing folder gives none. */
std::vector<fs::path> FilesIn(const fs::path &folder)
{
    std::vector<fs::path> files;
    std::error_code error;
    if (!fs::is_directory(folder, error))
    {
        return files;
    }
    for (const fs::directory_entry &entry : fs::directory_iterator(folder))
    {
        if (entry.is_regular_file() && !entry.path().filename().string().starts_with('.'))
        {
            files.push_back(entry.path());
        }
    }
    std::ranges::sort(files);
    return files;
}

std::string ReadBytes(const fs::path &path)
{
    std::ifstream stream(path, std::ios::binary);
    REQUIRE(stream);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

/** Runs the target over its corpus and its regression inputs. A corpus is never empty, so no input is a failure. */
void Replay(std::string_view name, loglib::fuzz::Target target)
{
    std::vector<fs::path> inputs = FilesIn(fs::path(LOGLIB_TEST_FUZZ_CORPUS_DIR) / name);
    const std::vector<fs::path> regressions = FilesIn(fs::path(LOGLIB_TEST_FUZZ_REGRESSIONS_DIR) / name);
    inputs.insert(inputs.end(), regressions.begin(), regressions.end());
    REQUIRE_FALSE(inputs.empty());

    for (const fs::path &input : inputs)
    {
        // An abort ends the process before Catch can report, so the input is named first.
        std::cout << "replay " << input.generic_string() << '\n' << std::flush;
        INFO("input " << input.generic_string());
        const std::string bytes = ReadBytes(input);
        target(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size());
    }
}

} // namespace

TEST_CASE("The query fuzz inputs replay cleanly", "[fuzz_replay]")
{
    Replay("query", loglib::fuzz::FuzzQuery);
}

TEST_CASE("The json fuzz inputs replay cleanly", "[fuzz_replay]")
{
    Replay("json", loglib::fuzz::FuzzJson);
}

TEST_CASE("The logfmt fuzz inputs replay cleanly", "[fuzz_replay]")
{
    Replay("logfmt", loglib::fuzz::FuzzLogfmt);
}

TEST_CASE("The csv fuzz inputs replay cleanly", "[fuzz_replay]")
{
    Replay("csv", loglib::fuzz::FuzzCsv);
}

TEST_CASE("The regex fuzz inputs replay cleanly", "[fuzz_replay]")
{
    Replay("regex", loglib::fuzz::FuzzRegex);
}

TEST_CASE("The regex_template fuzz inputs replay cleanly", "[fuzz_replay]")
{
    Replay("regex_template", loglib::fuzz::FuzzRegexTemplate);
}

TEST_CASE("The log_configuration fuzz inputs replay cleanly", "[fuzz_replay]")
{
    Replay("log_configuration", loglib::fuzz::FuzzLogConfiguration);
}

TEST_CASE("The timestamp fuzz inputs replay cleanly", "[fuzz_replay]")
{
    Replay("timestamp", loglib::fuzz::FuzzTimestamp);
}

TEST_CASE("The decompress fuzz inputs replay cleanly", "[fuzz_replay]")
{
    Replay("decompress", loglib::fuzz::FuzzDecompress);
}
