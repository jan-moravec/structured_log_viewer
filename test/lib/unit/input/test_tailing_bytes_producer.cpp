#include <loglib/core/error.hpp>
#include <loglib/input/internal/tailing_bytes_producer_test_access.hpp>
#include <loglib/input/tailing_bytes_producer.hpp>

#include <loglib_test/producers.hpp>
#include <test_common/temp_dir.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

using namespace loglib;
using loglib::internal::TailingBytesProducerTestAccess;
using namespace loglib_test;
using namespace std::chrono_literals;

namespace
{

/** The lines of a text without their newlines. A newline at the end adds no empty line. */
std::vector<std::string> SplitLines(std::string_view text)
{
    std::vector<std::string> lines;
    size_t start = 0;
    for (size_t i = 0; i < text.size(); ++i)
    {
        if (text[i] == '\n')
        {
            lines.emplace_back(text.substr(start, i - start));
            start = i + 1;
        }
    }
    if (start < text.size())
    {
        lines.emplace_back(text.substr(start));
    }
    return lines;
}

/** Polling only, ten times as often as in production, so the tests stay short. */
TailingBytesProducer::Options FastPollOptions()
{
    TailingBytesProducer::Options options;
    options.disableNativeWatcher = true;
    options.pollInterval = 25ms;
    options.rotationDebounce = 250ms;
    options.readChunkBytes = 4 * 1024;
    options.prefillChunkBytes = 4 * 1024;
    return options;
}

/**
 * Waits until the worker has counted at least target rotations, so a test does not guess when a busy runner schedules
 * it.
 */
[[nodiscard]] bool WaitForRotationCount(
    const TailingBytesProducer &source, size_t target, std::chrono::milliseconds deadline
)
{
    return test_common::WaitUntil(
        [&] { return TailingBytesProducerTestAccess::RotationCount(source) >= target; }, deadline
    );
}

} // namespace

TEST_CASE(
    "TailingBytesProducer pre-fill of last N complete lines on a small file", "[tailing_bytes_producer][fs-events]"
)
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "preset_lines.log";

    std::string content;
    for (int i = 0; i < 100; ++i)
    {
        content += "line " + std::to_string(i) + "\n";
    }
    test_common::WriteFile(path, content);

    TailingBytesProducer source(path, /*retentionLines=*/20, FastPollOptions());

    const std::string drained = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 20;
    });

    const auto lines = SplitLines(drained);
    REQUIRE(lines.size() == 20);
    CHECK(lines.front() == "line 80");
    CHECK(lines.back() == "line 99");
    // The producer reports the canonical path, which on Windows also expands the short names that temp_directory_path
    // may return.
    std::error_code ec;
    auto expected = std::filesystem::weakly_canonical(path, ec);
    if (ec || expected.empty())
    {
        expected = path;
    }
    CHECK(source.DisplayName() == expected.string());
}

TEST_CASE("TailingBytesProducer pre-fill on a file shorter than N", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "short.log";
    test_common::WriteFile(path, "a\nb\nc\n");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    const std::string drained = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 3;
    });

    const auto lines = SplitLines(drained);
    REQUIRE(lines.size() == 3);
    CHECK(lines[0] == "a");
    CHECK(lines[1] == "b");
    CHECK(lines[2] == "c");
}

/**
 * The pre-fill has to wake a parser that already waits, or the parser sleeps until the next poll. Many small reads
 * stretch the pre-fill, so the test thread is waiting before the bytes arrive.
 */
TEST_CASE("TailingBytesProducer Prefill notifies WaitForBytes immediately", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "notify_prefill.log";

    // About 500 KiB of short lines read 512 bytes at a time, so the pre-fill takes long enough for the test thread to
    // wait first.
    std::string content;
    constexpr int LINE_COUNT = 5000;
    content.reserve(LINE_COUNT * 110);
    for (int i = 0; i < LINE_COUNT; ++i)
    {
        content += "line " + std::to_string(i) + std::string(95, 'x') + "\n";
    }
    test_common::WriteFile(path, content);

    auto opts = FastPollOptions();
    // The poll interval is above the deadline of the test, so only the wake from the pre-fill can end the wait in time.
    opts.pollInterval = 10000ms;
    opts.prefillChunkBytes = 512;

    TailingBytesProducer source(path, /*retentionLines=*/LINE_COUNT - 1, opts);

    const auto waitStart = std::chrono::steady_clock::now();
    source.WaitForBytes(3000ms);
    const auto waitElapsed = std::chrono::steady_clock::now() - waitStart;

    // Generous for a slow disk and far below the poll interval.
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(waitElapsed) < 2000ms);

    // Verify the wake wasn't spurious by draining the expected lines.
    const std::string drained = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= LINE_COUNT - 1;
    });
    const auto lines = SplitLines(drained);
    CHECK(lines.size() == static_cast<size_t>(LINE_COUNT - 1));
}

TEST_CASE(
    "TailingBytesProducer pre-fill aborts gracefully on a file with no newlines within the scan budget",
    "[tailing_bytes_producer][fs-events]"
)
{
    // A large file without any newline must not hang the constructor. The pre-fill gives no lines, seeks to the end and
    // still follows later appends.
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "huge_line.log";
    test_common::WriteFile(path, std::string(2 * 1024 * 1024, 'x')); // 2 MiB, no line feed

    auto opts = FastPollOptions();
    opts.prefillMaxScanBytes = 128 * 1024; // well below the file size
    opts.prefillChunkBytes = 32 * 1024;    // smaller than the budget

    const auto ctorStart = std::chrono::steady_clock::now();
    TailingBytesProducer source(path, /*retentionLines=*/100, opts);
    const auto ctorElapsed = std::chrono::steady_clock::now() - ctorStart;
    CHECK(std::chrono::duration_cast<std::chrono::milliseconds>(ctorElapsed) < 5000ms);

    // No pre-fill lines should surface. Two passes of the worker give any spurious bytes the time to land.
    REQUIRE(test_common::WaitForPasses([&] { return TailingBytesProducerTestAccess::PollCount(source); }, 2));
    std::array<char, 1024> buf{};
    const size_t drained = source.Read(std::span<char>(buf));
    CHECK(drained == 0);

    // Tailing still works: appending a complete line produces it.
    test_common::AppendFile(path, "\nafter\n");
    const auto post = DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("after\n"); });
    CHECK(post.contains("after\n"));
    // The 2 MiB "xxx…" prefix must NOT have been synthesized into a line.
    CHECK_FALSE(post.contains("xxxxx"));
}

TEST_CASE(
    "TailingBytesProducer pre-fill keeps the complete lines inside the scan budget",
    "[tailing_bytes_producer][fs-events]"
)
{
    // The last 10 lines are about 10 KiB, far more than the 4 KiB scan budget. Pre-fill still delivers the complete
    // lines it scanned, instead of nothing.
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "long_lines.log";
    constexpr size_t LINE_BYTES = 1000;
    std::string content;
    for (int i = 0; i < 20; ++i)
    {
        std::string line = "line-" + std::to_string(i) + "-";
        line.resize(LINE_BYTES, 'x');
        content += line + "\n";
    }
    test_common::WriteFile(path, content);

    auto opts = FastPollOptions();
    opts.prefillMaxScanBytes = 4 * 1024;
    opts.prefillChunkBytes = 1024;
    TailingBytesProducer source(path, /*retentionLines=*/10, opts);

    const std::string drained = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return acc.contains("line-19-") && acc.ends_with('\n');
    });

    std::vector<std::string> lines;
    size_t start = 0;
    while (start < drained.size())
    {
        const size_t end = drained.find('\n', start);
        REQUIRE(end != std::string::npos);
        lines.push_back(drained.substr(start, end - start));
        start = end + 1;
    }
    REQUIRE_FALSE(lines.empty());
    CHECK(lines.size() < 10);
    for (const std::string &line : lines)
    {
        CHECK(line.size() == LINE_BYTES);
        CHECK(line.starts_with("line-"));
    }
    CHECK(lines.back().starts_with("line-19-"));
}

TEST_CASE("TailingBytesProducer detects growth across many small writes", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "growth.log";
    test_common::WriteFile(path, ""); // start empty

    TailingBytesProducer source(path, /*retentionLines=*/10, FastPollOptions());

    constexpr int COUNT = 25;
    std::thread writer([&] {
        for (int i = 0; i < COUNT; ++i)
        {
            test_common::AppendFile(path, "g" + std::to_string(i) + "\n");
            std::this_thread::sleep_for(5ms); // paces the writer, so that the lines arrive one by one
        }
    });

    const std::string drained = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= COUNT;
    });
    writer.join();

    const auto lines = SplitLines(drained);
    REQUIRE(lines.size() >= static_cast<size_t>(COUNT));
    for (size_t i = 0; i < static_cast<size_t>(COUNT); ++i)
    {
        CHECK(lines[i] == "g" + std::to_string(i));
    }
}

TEST_CASE("TailingBytesProducer recovers from rename-and-create rotation", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "rotate.log";
    const auto rotatedPath = dir.Path() / "rotate.log.1";
    test_common::WriteFile(path, "pre1\npre2\n");

    std::atomic<int> rotationFires{0};
    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());
    source.SetRotationCallback([&] { rotationFires.fetch_add(1, std::memory_order_release); });

    // Drain pre-rotation lines.
    const auto prefilled = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 2;
    });
    auto preLines = SplitLines(prefilled);
    REQUIRE(preLines.size() == 2);
    CHECK(preLines[0] == "pre1");
    CHECK(preLines[1] == "pre2");

    // Rename then create a fresh file at the original path.
    std::filesystem::rename(path, rotatedPath);
    test_common::WriteFile(path, "post1\npost2\n");

    const auto post = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 2;
    });
    const auto postLines = SplitLines(post);
    REQUIRE(postLines.size() >= 2);
    CHECK(postLines[0] == "post1");
    CHECK(postLines[1] == "post2");
    CHECK(rotationFires.load(std::memory_order_acquire) >= 1);
    CHECK(TailingBytesProducerTestAccess::RotationCount(source) >= 1);
}

TEST_CASE("TailingBytesProducer recovers from copytruncate rotation", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "copytrunc.log";
    test_common::WriteFile(path, "old1\nold2\nold3\n");

    std::atomic<int> rotationFires{0};
    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());
    source.SetRotationCallback([&] { rotationFires.fetch_add(1, std::memory_order_release); });

    const auto pre = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 3;
    });
    CHECK(pre == "old1\nold2\nold3\n");

    // As copytruncate rotation does: the file is emptied in place.
    test_common::WriteFile(path, "");
    REQUIRE(WaitForRotationCount(source, 1, 60000ms)); // the worker has seen the empty file
    test_common::AppendFile(path, "new1\nnew2\n");

    const auto post = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 2;
    });
    const auto postLines = SplitLines(post);
    REQUIRE(postLines.size() >= 2);
    CHECK(postLines[0] == "new1");
    CHECK(postLines[1] == "new2");
    CHECK(rotationFires.load(std::memory_order_acquire) >= 1);
}

TEST_CASE("TailingBytesProducer recovers from in-place truncate", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "inplace_trunc.log";
    test_common::WriteFile(path, "x1\nx2\nx3\n");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    const auto pre = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 3;
    });
    CHECK(pre == "x1\nx2\nx3\n");

    // The file is truncated in place by writing it anew.
    test_common::WriteFile(path, "");
    REQUIRE(WaitForRotationCount(source, 1, 60000ms));
    test_common::AppendFile(path, "y1\n");

    const auto post = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 1;
    });
    const auto postLines = SplitLines(post);
    REQUIRE_FALSE(postLines.empty());
    CHECK(postLines[0] == "y1");
    CHECK(TailingBytesProducerTestAccess::RotationCount(source) >= 1);
}

TEST_CASE(
    "TailingBytesProducer keeps ingesting while the consumer is paused (rotation included)",
    "[tailing_bytes_producer][fs-events]"
)
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "paused.log";
    test_common::WriteFile(path, "p1\np2\n");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    // Nothing is read while the file rotates, and the worker still has to see it. The pre-fill sets the read offset
    // that shows the truncation.
    source.WaitForBytes(60000ms);
    test_common::WriteFile(path, ""); // truncate
    // The new content is as long as the old one, so a poll that misses the empty file cannot see the rotation. The test
    // waits until the worker has counted it.
    REQUIRE(WaitForRotationCount(source, 1, 60000ms));
    test_common::AppendFile(path, "q1\nq2\n");

    const auto drained = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 4;
    });
    const auto lines = SplitLines(drained);
    REQUIRE(lines.size() >= 4);
    CHECK(lines[0] == "p1");
    CHECK(lines[1] == "p2");
    CHECK(lines[2] == "q1");
    CHECK(lines[3] == "q2");
}

TEST_CASE("TailingBytesProducer discards partial line on rotation", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "partial_rot.log";
    // Note: no trailing newline → "incomplete" stays in the partial-line buffer.
    test_common::WriteFile(path, "complete\nincomplete");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    // Drain "complete" first.
    const auto first = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 1;
    });
    auto firstLines = SplitLines(first);
    REQUIRE_FALSE(firstLines.empty());
    CHECK(firstLines[0] == "complete");

    // A truncation in place. The partial line is discarded.
    test_common::WriteFile(path, "");
    REQUIRE(WaitForRotationCount(source, 1, 60000ms));
    test_common::AppendFile(path, "after\n");

    const auto post = DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("after\n"); });
    const auto postLines = SplitLines(post);
    REQUIRE_FALSE(postLines.empty());
    CHECK(postLines.back() == "after");
    // The partial "incomplete" must NEVER appear.
    CHECK_FALSE(post.contains("incomplete"));
}

TEST_CASE("TailingBytesProducer flushes the partial line on Stop", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "partial_stop.log";
    test_common::WriteFile(path, "first\ntrailing-no-newline");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    const auto pre = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 1;
    });
    auto preLines = SplitLines(pre);
    REQUIRE_FALSE(preLines.empty());
    CHECK(preLines[0] == "first");

    // Stop flushes the partial line as a last line.
    source.Stop();

    const auto post = DrainUntil(source, 60000ms, [&](const std::string & /*acc*/) { return source.IsClosed(); });
    const auto postLines = SplitLines(post);
    REQUIRE_FALSE(postLines.empty());
    CHECK(postLines.back() == "trailing-no-newline");
    CHECK(source.IsClosed());
}

TEST_CASE(
    "TailingBytesProducer Stop unblocks WaitForBytes parked on an idle file", "[tailing_bytes_producer][fs-events]"
)
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "idle.log";
    test_common::WriteFile(path, ""); // empty; worker will park waiting for growth

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    std::atomic<bool> waitReturned{false};
    std::atomic<bool> waiterEntering{false};
    const auto waitStart = std::chrono::steady_clock::now();
    std::thread waiter([&] {
        waiterEntering.store(true, std::memory_order_release);
        source.WaitForBytes(5s);
        waitReturned.store(true, std::memory_order_release);
    });

    // The waiter parks first, so Stop has something to wake.
    test_common::LetWaiterPark(waiterEntering);
    source.Stop();
    waiter.join();
    const auto elapsed = std::chrono::steady_clock::now() - waitStart;

    CHECK(waitReturned.load(std::memory_order_acquire));
    // 500 ms budget for stop+I/O unwind; idle case is well under.
    CHECK(elapsed < 5000ms);
}

TEST_CASE(
    "TailingBytesProducer reports several rotations in one debounce window once", "[tailing_bytes_producer][fs-events]"
)
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "debounce.log";
    test_common::WriteFile(path, "seed\n");

    auto opts = FastPollOptions();
    // The callback runs at the start of the window, so a long window does not slow the test down. It keeps the three
    // rotations in one window on a busy machine. The short polls let the worker see each rotation.
    opts.rotationDebounce = 60000ms;
    opts.pollInterval = 5ms;

    std::atomic<int> rotationFires{0};
    TailingBytesProducer source(path, /*retentionLines=*/100, opts);
    source.SetRotationCallback([&] { rotationFires.fetch_add(1, std::memory_order_release); });

    // The pre-fill is read first, so the worker starts from a steady offset.
    const auto seed = DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("seed\n"); });
    CHECK(seed == "seed\n");

    // Each rename and create changes the identity of the path. A slow machine can miss one if the next follows at once,
    // so the test waits for the count.
    for (int i = 0; i < 3; ++i)
    {
        const auto rotated = dir.Path() / ("debounce.log." + std::to_string(i));
        std::filesystem::rename(path, rotated);
        test_common::WriteFile(path, "rot" + std::to_string(i) + "\n");
        REQUIRE(WaitForRotationCount(source, static_cast<size_t>(i + 1), 60000ms));
    }

    // Drain so we know the worker has processed at least the last rotation.
    const auto rotatedLines =
        DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("rot2\n"); });
    CHECK(rotatedLines.ends_with("rot2\n"));

    // Every rotation is counted, while the callback runs once for each debounce window.
    CHECK(TailingBytesProducerTestAccess::RotationCount(source) >= 3);
    CHECK(rotationFires.load(std::memory_order_acquire) == 1);
}

TEST_CASE("TailingBytesProducer throws on initial open failure", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "does_not_exist.log";

    CHECK_THROWS_AS(TailingBytesProducer(path, 100, FastPollOptions()), IoError);
}

TEST_CASE("TailingBytesProducer Stop after natural drain leaves IsClosed true", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "simple.log";
    test_common::WriteFile(path, "only\n");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());
    const auto drained = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 1;
    });
    CHECK(SplitLines(drained).front() == "only");

    source.Stop();
    // Allow the worker time to observe the stop flag and exit.
    CHECK(test_common::WaitUntil([&] { return source.IsClosed(); }, 60000ms));

    // Subsequent Read returns 0 with IsClosed true.
    std::array<char, 8> buf{};
    CHECK(source.Read(std::span<char>(buf)) == 0);
    CHECK(source.IsClosed());
}

TEST_CASE(
    "TailingBytesProducer reports SourceStatus::Waiting while the file is missing",
    "[tailing_bytes_producer][fs-events]"
)
{
    // A file that disappears makes the source wait, and a file that comes back makes it run again, with one status
    // change for each.
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "status.log";
    test_common::WriteFile(path, "seed\n");

    std::mutex statusMu;
    std::vector<SourceStatus> observed;

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());
    source.SetStatusCallback([&](SourceStatus s) {
        const std::scoped_lock lock(statusMu);
        observed.push_back(s);
    });

    // Setting the callback reports the current status at once, so the first value is Running and is dropped before the
    // file changes.
    {
        const std::scoped_lock lock(statusMu);
        REQUIRE_FALSE(observed.empty());
        CHECK(observed.front() == SourceStatus::Running);
        observed.clear();
    }

    // The pre-fill is read first, so the worker is following the file when it changes.
    const auto seed = DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("seed\n"); });
    CHECK(seed == "seed\n");

    // Delete the file → branch (ii) → Waiting.
    std::filesystem::remove(path);

    CHECK(
        test_common::WaitUntil(
            [&] {
                {
                    const std::scoped_lock lock(statusMu);
                    if (!observed.empty() && observed.back() == SourceStatus::Waiting)
                    {
                        return true;
                    }
                }
                std::array<char, 256> buf{};
                source.Read(std::span<char>(buf));
                return false;
            },
            60000ms,
            25ms
        )
    );

    {
        const std::scoped_lock lock(statusMu);
        REQUIRE_FALSE(observed.empty());
        CHECK(observed.front() == SourceStatus::Waiting);
    }

    // Re-create the file — branch (i) / (ii-reopened) → Running.
    test_common::WriteFile(path, "after\n");

    CHECK(
        test_common::WaitUntil(
            [&] {
                {
                    const std::scoped_lock lock(statusMu);
                    if (!observed.empty() && observed.back() == SourceStatus::Running)
                    {
                        return true;
                    }
                }
                std::array<char, 256> buf{};
                source.Read(std::span<char>(buf));
                return false;
            },
            60000ms,
            25ms
        )
    );

    const std::scoped_lock lock(statusMu);
    REQUIRE(observed.size() >= 2);
    CHECK(observed.back() == SourceStatus::Running);

    // A status is reported only when it changes.
    for (size_t i = 1; i < observed.size(); ++i)
    {
        CHECK(observed[i] != observed[i - 1]);
    }
}

TEST_CASE(
    "TailingBytesProducer delivers every line once and in order across repeated rotations",
    "[tailing_bytes_producer][fs-events]"
)
{
    constexpr int ROUNDS = 6;
    constexpr int LINES_PER_ROUND = 40;
    constexpr int TOTAL_LINES = ROUNDS * LINES_PER_ROUND;

    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "rotating.log";
    test_common::WriteFile(path, "");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    const auto lineText = [](int number) { return std::format("line-{:05d}\n", number); };

    std::atomic<int> linesSeen{0};

    // The writer writes numbered lines and rotates after each round, in turn by rename and create and by copy and
    // truncate. A rename may follow the write at once, because the producer reads the renamed file to its end. Copy and
    // truncate loses what the reader has not read, so that rotation waits until it has every line.
    std::thread writer([&] {
        int next = 0;
        for (int round = 0; round < ROUNDS; ++round)
        {
            std::string chunk;
            for (int i = 0; i < LINES_PER_ROUND; ++i)
            {
                chunk += lineText(next++);
            }
            test_common::AppendFile(path, chunk);
            const bool byRename = round % 2 == 0;
            if (round == ROUNDS - 1 || (!byRename && !test_common::WaitUntil([&] {
                    return linesSeen.load(std::memory_order_acquire) >= next;
                })))
            {
                return;
            }

            const auto rotated = dir.Path() / ("rotating.log." + std::to_string(round));
            if (byRename)
            {
                std::filesystem::rename(path, rotated);
                test_common::WriteFile(path, "");
            }
            else
            {
                std::filesystem::copy_file(path, rotated);
                test_common::WriteFile(path, "");
            }
            // The worker must see the new, empty file before it grows again, or a truncation to the same size could go
            // unnoticed.
            if (!WaitForRotationCount(source, static_cast<size_t>(round) + 1, 60000ms))
            {
                return;
            }
        }
    });

    const std::string received = DrainUntil(source, 60000ms, [&](const std::string &acc) {
        const int count = static_cast<int>(std::count(acc.begin(), acc.end(), '\n'));
        linesSeen.store(count, std::memory_order_release);
        return count >= TOTAL_LINES;
    });
    // Let the writer finish before the checks, and unblock it if the reader gave up.
    linesSeen.store(TOTAL_LINES, std::memory_order_release);
    writer.join();

    const std::vector<std::string> lines = SplitLines(received);
    REQUIRE(lines.size() == static_cast<size_t>(TOTAL_LINES));
    for (int i = 0; i < TOTAL_LINES; ++i)
    {
        REQUIRE(lines[static_cast<size_t>(i)] + "\n" == lineText(i));
    }
    CHECK(TailingBytesProducerTestAccess::RotationCount(source) >= static_cast<size_t>(ROUNDS - 1));
}

namespace
{

using test_common::WaitUntil;

/** Appends what can be read right now, without waiting, which DrainUntil does not do. */
std::string DrainTo(TailingBytesProducer &producer, std::string &collected)
{
    std::array<char, 4096> buffer{};
    for (size_t got = producer.Read(buffer); got != 0; got = producer.Read(buffer))
    {
        collected.append(buffer.data(), got);
    }
    return collected;
}

} // namespace

TEST_CASE("Tailing delivers bytes written before a rename rotation", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("rotate");
    const std::filesystem::path path = dir.Write("app.log", "one\n");

    TailingBytesProducer::Options options;
    options.disableNativeWatcher = true;
    options.pollInterval = 200ms;
    TailingBytesProducer producer(path, 10, options);

    std::string collected;
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("one\n"); }));

    // All within one poll interval, so the worker first sees the new file.
    test_common::AppendFile(path, "two\nthree-without-newline");
    std::filesystem::rename(path, dir.Path() / "app.log.1");
    (void)dir.Write("app.log", "four\n");

    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("four\n"); }));
    CHECK(collected.contains("two\n"));
    CHECK(collected.contains("three-without-newline\n"));
    producer.Stop();
}

TEST_CASE("Tailing drops an oversized line and resumes after it", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail_limit");
    const std::filesystem::path path = dir.Write("app.log", "start\n");

    TailingBytesProducer::Options options;
    options.disableNativeWatcher = true;
    options.pollInterval = 10ms;
    options.readChunkBytes = 1024;
    options.maxLineBytes = 1024;
    TailingBytesProducer producer(path, 10, options);

    // Appending after pre-fill keeps the long line out of the one big pre-fill read.
    std::string collected;
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("start\n"); }));
    test_common::AppendFile(path, std::string(5000, 'x') + "\nnext\n");
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("next\n"); }));
    CHECK(collected == "start\nnext\n");
    CHECK(producer.DroppedByteCount() > 0);
    producer.Stop();
}

TEST_CASE("Tailing pauses reading while the queue is full and loses nothing", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail_queue");
    const std::filesystem::path path = dir.Write("app.log", "start\n");

    TailingBytesProducer::Options options;
    options.disableNativeWatcher = true;
    options.pollInterval = 5ms;
    options.readChunkBytes = 1024;
    options.maxQueueBytes = 4096;
    TailingBytesProducer producer(path, 10, options);

    // Pre-fill keeps only the last lines, so append after it has run.
    std::string collected;
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("start\n"); }));

    std::string appended;
    for (int i = 0; i < 2000; ++i)
    {
        appended += "line " + std::to_string(i) + "\n";
    }
    test_common::AppendFile(path, appended);
    const std::string expected = "start\n" + appended;
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).size() >= expected.size(); }));
    CHECK(collected == expected);
    producer.Stop();
}

TEST_CASE("Tailing does not read a rotated file past the queue limit", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail_rotate_queue");
    const std::filesystem::path path = dir.Write("app.log", "start\n");

    TailingBytesProducer::Options options;
    options.disableNativeWatcher = true;
    options.pollInterval = 5ms;
    options.readChunkBytes = 1024;
    options.maxQueueBytes = 4096;
    TailingBytesProducer producer(path, 10, options);

    std::string collected;
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("start\n"); }));

    std::string appended;
    for (int i = 0; i < 2000; ++i)
    {
        appended += "line " + std::to_string(i) + "\n";
    }
    test_common::AppendFile(path, appended);
    std::filesystem::rename(path, dir.Path() / "app.log.1");
    (void)dir.Write("app.log", "after\n");

    // With nothing consumed, the drain stays parked and the rotation cannot finish. A parked worker finishes no pass,
    // so only time can show that it stays parked.
    test_common::SleepToProveAbsence(100ms);
    CHECK(TailingBytesProducerTestAccess::RotationCount(producer) == 0);

    const std::string expected = "start\n" + appended + "after\n";
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).size() >= expected.size(); }, 60s));
    CHECK(collected == expected);
    CHECK(TailingBytesProducerTestAccess::RotationCount(producer) >= 1);
    producer.Stop();
}

TEST_CASE("Tailing keeps a partial line while a rotated path is missing", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail_rotate_partial");
    const std::filesystem::path path = dir.Write("app.log", "start\n");
    const std::filesystem::path rotated = dir.Path() / "app.log.1";

    TailingBytesProducer::Options options;
    options.disableNativeWatcher = true;
    options.pollInterval = 5ms;
    TailingBytesProducer producer(path, 10, options);

    std::string collected;
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("start\n"); }, 60s));

    // Each step waits for two worker passes, so the worker has read the file after the step and before the next one.
    test_common::AppendFile(path, "first half");
    REQUIRE(test_common::WaitForPasses([&] { return TailingBytesProducerTestAccess::PollCount(producer); }, 2));

    // The worker sees the path missing while its handle can still read the file.
    std::filesystem::rename(path, rotated);
    REQUIRE(test_common::WaitForPasses([&] { return TailingBytesProducerTestAccess::PollCount(producer); }, 2));
    test_common::AppendFile(rotated, ", second half\n");
    REQUIRE(test_common::WaitForPasses([&] { return TailingBytesProducerTestAccess::PollCount(producer); }, 2));
    (void)dir.Write("app.log", "after\n");

    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("after\n"); }, 60s));
    CHECK(collected == "start\nfirst half, second half\nafter\n");
    producer.Stop();
}

TEST_CASE("TailingBytesProducer throws IoError with a code for a file that does not exist", "[tailing_bytes_producer]")
{
    const test_common::TempDir dir("documented_exceptions_tail");
    CHECK_THROWS_MATCHES(
        TailingBytesProducer(dir.Path() / "missing.log", 100),
        IoError,
        Catch::Matchers::Predicate<IoError>(
            [](const IoError &error) { return static_cast<bool>(error.Code()); }, "has an error code"
        )
    );
}

TEST_CASE("A file renamed away and back is followed again without a rotation", "[tailing_bytes_producer][fs-events]")
{
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "away.log";
    const auto aside = dir.Path() / "aside.txt";
    test_common::WriteFile(path, "seed\n");

    std::atomic<SourceStatus> status{SourceStatus::Running};
    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());
    source.SetStatusCallback([&](SourceStatus s) { status = s; });
    CHECK(DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("seed\n"); }) == "seed\n");

    std::filesystem::rename(path, aside);
    REQUIRE(test_common::WaitUntil([&] { return status == SourceStatus::Waiting; }, 60000ms));
    std::filesystem::rename(aside, path);
    REQUIRE(test_common::WaitUntil([&] { return status == SourceStatus::Running; }, 60000ms));

    test_common::AppendFile(path, "after\n");
    CHECK(DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("after\n"); }) == "after\n");
    CHECK(TailingBytesProducerTestAccess::RotationCount(source) == 0);
}

#ifndef _WIN32
TEST_CASE(
    "A new file that cannot be read is opened once its permissions allow it", "[tailing_bytes_producer][fs-events]"
)
{
    if (::geteuid() == 0)
    {
        SKIP("root reads a file whatever its permissions are");
    }
    const test_common::TempDir dir("tail");
    const auto path = dir.Path() / "locked.log";
    test_common::WriteFile(path, "seed\n");

    std::atomic<SourceStatus> status{SourceStatus::Running};
    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());
    source.SetStatusCallback([&](SourceStatus s) { status = s; });
    CHECK(DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("seed\n"); }) == "seed\n");

    // The new file takes the place of the old one with no permissions.
    const auto locked = dir.Path() / "locked.new";
    test_common::WriteFile(locked, "after\n");
    std::filesystem::permissions(locked, std::filesystem::perms::none);
    std::filesystem::rename(locked, path);
    REQUIRE(test_common::WaitUntil([&] { return status == SourceStatus::Waiting; }, 60000ms));

    std::filesystem::permissions(path, std::filesystem::perms::owner_read);
    CHECK(DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("after\n"); }) == "after\n");
    CHECK(status == SourceStatus::Running);
}
#endif
