#include <loglib/config/log_configuration.hpp>
#include <loglib/input/stdin_peek.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib_test/common.hpp>

#include <test_common/pipe.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace loglib_test;

using loglib::IsStdinInteractive;
using loglib::PeekStdin;
using test_common::Pipe;
using namespace std::chrono_literals;

namespace
{

/// RAII helper: swap the process's standard input for @p pipe's
/// read end. Restores the previous stdin in the destructor so
/// sibling tests (and the CTest driver) see their original FD 0.
class StdinRedirect
{
public:
    explicit StdinRedirect(Pipe &pipe)
#ifdef _WIN32
        : mPrevious(::GetStdHandle(STD_INPUT_HANDLE))
#else
        : mPrevious(::dup(STDIN_FILENO))
#endif
    {
#ifdef _WIN32
        REQUIRE(::SetStdHandle(STD_INPUT_HANDLE, pipe.ReadEnd()) != 0);
#else
        REQUIRE(mPrevious >= 0);
        REQUIRE(::dup2(pipe.ReadEnd(), STDIN_FILENO) >= 0);
#endif
    }

    // NOLINTNEXTLINE(bugprone-exception-escape)
    ~StdinRedirect() noexcept
    {
#ifdef _WIN32
        ::SetStdHandle(STD_INPUT_HANDLE, mPrevious);
#else
        if (mPrevious >= 0)
        {
            ::dup2(mPrevious, STDIN_FILENO);
            ::close(mPrevious);
        }
#endif
    }

    StdinRedirect(const StdinRedirect &) = delete;
    StdinRedirect &operator=(const StdinRedirect &) = delete;

private:
#ifdef _WIN32
    HANDLE mPrevious = nullptr;
#else
    int mPrevious = -1;
#endif
};

} // namespace

TEST_CASE("IsStdinInteractive returns false when stdin is a pipe", "[stdin_peek]")
{
    // We can't portably assert the "true" branch without a real
    // controlling terminal, but the false branch is the one that
    // the app relies on to *not* refuse a piped stdin session.
    Pipe pipe;
    const StdinRedirect redirect(pipe);
    CHECK_FALSE(IsStdinInteractive());
}

TEST_CASE("PeekStdin delivers piped bytes up to the byte budget", "[stdin_peek]")
{
    Pipe pipe;
    const StdinRedirect redirect(pipe);

    const std::string payload = "hello, stdin peek\n";
    pipe.Write(payload);
    pipe.CloseWrite();

    const std::string peek = PeekStdin(/*budget=*/1024, 2000ms);
    CHECK(peek == payload);
}

TEST_CASE("PeekStdin honours the byte budget", "[stdin_peek]")
{
    Pipe pipe;
    const StdinRedirect redirect(pipe);

    // Producer writes more than the budget wants; only the first
    // `budget` bytes may be drained.
    const std::string payload(4096, 'x');
    pipe.Write(payload);
    pipe.CloseWrite();

    const std::size_t budget = 128;
    const std::string peek = PeekStdin(budget, 2000ms);
    CHECK(peek.size() == budget);
    CHECK(peek == payload.substr(0, budget));
}

TEST_CASE("PeekStdin returns immediately on EOF", "[stdin_peek]")
{
    Pipe pipe;
    const StdinRedirect redirect(pipe);

    pipe.CloseWrite();

    const auto start = std::chrono::steady_clock::now();
    const std::string peek = PeekStdin(/*budget=*/1024, 5000ms);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(peek.empty());
    CHECK(elapsed < 1000ms);
}

TEST_CASE("PeekStdin stops at the timeout when the producer is silent", "[stdin_peek]")
{
    Pipe pipe;
    const StdinRedirect redirect(pipe);

    // Producer writes eventually, but the timeout is short enough
    // that the peek must give up first. Do NOT close the write
    // end: an EOF would let the peek exit early via the "clean
    // EOF" branch rather than the deadline branch.
    std::atomic<bool> peekReturned{false};
    std::thread lateWriter([&] {
        static_cast<void>(test_common::WaitUntil([&] { return peekReturned.load(std::memory_order_acquire); }));
        pipe.Write("late bytes\n");
    });

    const auto timeout = 100ms;
    const auto start = std::chrono::steady_clock::now();
    const std::string peek = PeekStdin(/*budget=*/1024, timeout);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    peekReturned.store(true, std::memory_order_release);
    CHECK(peek.empty());
    // A deadline that guards a peek that never returns, not a speed claim.
    CHECK(elapsed < timeout + 10s);

    // Join the late writer before the pipe fixture is destroyed.
    lateWriter.join();
    pipe.CloseWrite();
}

TEST_CASE("PeekStdin bytes and a file head give the same detection for the same content", "[stdin_peek]")
{
    // The stdin path drives its format decision through the peek -> DetectFormat -> read-ahead handshake. File-backed
    // opens run DetectFormat on the head of the file. Assert both reach the same verdict for identical bytes.
    struct Sample
    {
        std::string_view label;
        std::string_view bytes;
        loglib::LogFormat expected;
    };
    const Sample samples[] = {
        {
            .label = "json",
            .bytes = R"({"level":"info","message":"first"}
{"level":"warn","message":"second"}
)",
            .expected = loglib::LogFormat::Json,
        },
        {
            .label = "logfmt",
            .bytes = "level=info msg=first\nlevel=warn msg=second\n",
            .expected = loglib::LogFormat::Logfmt,
        },
        {.label = "csv", .bytes = "level,message\ninfo,first\nwarn,second\n", .expected = loglib::LogFormat::Csv},
        {
            .label = "regex-syslog",
            .bytes = "Apr 28 04:02:03 host-a systemd: System starting\n"
                     "Jun 27 01:47:20 host-b configd[17]: network changed\n",
            .expected = loglib::LogFormat::Regex,
        },
    };

    for (const Sample &s : samples)
    {
        INFO("sample: " << s.label);

        // Stdin path.
        Pipe pipe;
        const StdinRedirect redirect(pipe);
        pipe.Write(s.bytes);
        pipe.CloseWrite();
        const std::string peek = PeekStdin(loglib::PROBE_BYTES_BUDGET, 2000ms);
        REQUIRE_FALSE(peek.empty());
        const loglib::FormatSpec viaStdin = loglib::DetectFormat(peek).value_or(loglib::FormatSpec{});

        // File path.
        const auto tempPath = std::filesystem::temp_directory_path() /
                              (std::string("stdin_peek_parity_") + std::string(s.label) + ".log");
        {
            std::ofstream out(tempPath, std::ios::binary | std::ios::trunc);
            REQUIRE(out.is_open());
            out.write(s.bytes.data(), static_cast<std::streamsize>(s.bytes.size()));
        }
        const loglib::FormatSpec viaFile =
            loglib::DetectFormat(loglib::ReadProbeHead(tempPath)).value_or(loglib::FormatSpec{});
        std::error_code ec;
        std::filesystem::remove(tempPath, ec);

        CHECK(viaStdin.format == s.expected);
        CHECK(viaFile.format == s.expected);
        CHECK(viaStdin.format == viaFile.format);
        CHECK(viaStdin.regex.pattern == viaFile.regex.pattern);
    }
}
