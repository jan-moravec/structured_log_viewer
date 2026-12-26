#include "commands.hpp"
#include "console.hpp"
#include "options.hpp"

#include <loglib/core/error.hpp>
#include <loglib/core/stop_token.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <sys/types.h>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

// Only glibc can run code on each write to a FILE, which is what stops the command at an exact point.
#ifdef __GLIBC__

namespace
{

/** What a stream does when a command writes to it: request a stop as soon as the text holds the marker. */
struct StopOnText
{
    loglib::StopSource source;
    std::string_view marker;

    static ssize_t Write(void *cookie, const char *data, std::size_t size)
    {
        auto *const self = static_cast<StopOnText *>(cookie);
        if (std::string_view(data, size).contains(self->marker))
        {
            self->source.RequestStop();
        }
        return static_cast<ssize_t>(size);
    }
};

using File = std::unique_ptr<std::FILE, int (*)(std::FILE *)>;

/** Runs a command line whose diagnostics request the stop. What it prints goes to output, also when it throws. */
void RunStoppedAt(std::string_view marker, std::vector<std::string> words, std::string &output)
{
    std::vector<char *> argv;
    argv.reserve(words.size());
    for (std::string &word : words)
    {
        argv.push_back(word.data());
    }
    const auto options = slp::ParseArguments(static_cast<int>(argv.size()), argv.data());
    REQUIRE(options.has_value());

    StopOnText stop{.source = {}, .marker = marker};
    const slp::RuntimeContext runtime{.stop = stop.source.GetToken(), .timeZone = {}, .logger = {}};
    const File err(
        fopencookie(&stop, "w", {.read = nullptr, .write = &StopOnText::Write, .seek = nullptr, .close = nullptr}),
        &std::fclose
    );
    const auto collect = [](void *cookie, const char *data, std::size_t size) -> ssize_t {
        static_cast<std::string *>(cookie)->append(data, size);
        return static_cast<ssize_t>(size);
    };
    const File out(
        fopencookie(&output, "w", {.read = nullptr, .write = collect, .seek = nullptr, .close = nullptr}), &std::fclose
    );
    REQUIRE(err);
    REQUIRE(out);
    slp::Console console(out.get(), err.get(), slp::CommandName(options->command), options->global);
    std::visit(
        [&]<typename T>(const T &command) {
            if constexpr (std::is_same_v<T, slp::StatsOptions>)
            {
                (void)slp::RunStats(command, options->global, console, runtime);
            }
            else if constexpr (std::is_same_v<T, slp::SchemaOptions>)
            {
                (void)slp::RunSchema(command, options->global, console, runtime);
            }
            else if constexpr (std::is_same_v<T, slp::QueryOptions>)
            {
                (void)slp::RunQuery(command, options->global, console, runtime);
            }
        },
        options->command
    );
}

} // namespace

TEST_CASE("slp prints no report and saves no session when it is stopped after the load", "[cli][cancellation]")
{
    const test_common::TempDir dir("cancellation");
    // The bad line makes schema write a diagnostic between the load and its report.
    const std::string log =
        dir.Write("a.jsonl", "{\"ts\":\"2024-01-01T00:00:00Z\",\"level\":\"info\"}\n{ bad\n").string();
    const std::string templates = dir.Path().string();

    const std::filesystem::path session = dir.Path() / "session.json";

    struct Case
    {
        std::string_view marker;
        std::vector<std::string> words;
    };
    const std::vector<Case> cases = {
        {.marker = "stage=filter", .words = {"stats", "--by", "level"}},
        {.marker = "stage=filter", .words = {"stats", "--by", "time"}},
        {.marker = "stage=filter", .words = {"stats", "--by", "column", "--column", "level"}},
        {.marker = "stage=filter", .words = {"query", "--count"}},
        {.marker = "stage=filter", .words = {"query"}},
        {.marker = "stage=filter", .words = {"query", "--save-session", session.string()}},
        {.marker = "could not be parsed", .words = {"schema"}},
    };
    for (const Case &example : cases)
    {
        std::vector<std::string> words = {"slp", "-v", "--template-dir", templates};
        words.insert(words.end(), example.words.begin(), example.words.end());
        words.push_back(log);
        CAPTURE(example.words);
        std::string output;
        CHECK_THROWS_AS(RunStoppedAt(example.marker, words, output), loglib::OperationCancelled);
        CHECK(output.empty());
        CHECK_FALSE(std::filesystem::exists(session));
    }
}

#endif
