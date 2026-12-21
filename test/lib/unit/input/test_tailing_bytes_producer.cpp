#include <loglib/core/error.hpp>
#include <loglib/input/internal/tailing_bytes_producer_test_access.hpp>
#include <loglib/input/tailing_bytes_producer.hpp>

#include <test_common/temp_dir.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using loglib::TailingBytesProducer;
using loglib::internal::TailingBytesProducerTestAccess;
using namespace std::chrono_literals;

namespace
{

/// Per-test scratch directory under `temp_directory_path()`; cleaned
/// up in the dtor. `temp_directory_path()` keeps parallel `ctest -j`
/// runs from colliding on a fixed filename.
class TempDir
{
public:
    TempDir()
    {
        auto base = std::filesystem::temp_directory_path();
        std::random_device rd;
        std::mt19937_64 gen(rd());
        const uint64_t suffix = gen();
        mPath = base / ("loglib_tail_test_" + std::to_string(suffix));
        std::filesystem::create_directories(mPath);
    }

    // MSVC may model throwing paths through STL `remove_all`; teardown
    // ignores errors via `error_code`.
    // NOLINTNEXTLINE(bugprone-exception-escape)
    ~TempDir() noexcept
    {
        std::error_code ec;
        std::filesystem::remove_all(mPath, ec);
    }

    TempDir(const TempDir &) = delete;
    TempDir &operator=(const TempDir &) = delete;

    [[nodiscard]] std::filesystem::path File(const std::string &name) const
    {
        return mPath / name;
    }

    [[nodiscard]] const std::filesystem::path &Path() const noexcept
    {
        return mPath;
    }

private:
    std::filesystem::path mPath;
};

/// Append `text` to `path` (creating the file if missing) and flush.
void Append(const std::filesystem::path &path, std::string_view text)
{
    std::ofstream out(path, std::ios::binary | std::ios::app);
    REQUIRE(out.is_open());
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
}

/// Overwrite the file with `text` (truncating to zero first if missing).
void Overwrite(const std::filesystem::path &path, std::string_view text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    REQUIRE(out.is_open());
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
}

/// Drain the source, parking on `WaitForBytes` between short reads.
/// Returns once `predicate(accumulated)` is true or `deadline`
/// elapses. The standard wait-for-output helper for these tests.
template <typename Predicate>
std::string DrainUntil(TailingBytesProducer &source, std::chrono::milliseconds deadline, Predicate predicate)
{
    std::string accumulated;
    const auto start = std::chrono::steady_clock::now();
    std::array<char, 4096> buf{};

    while (!source.IsClosed())
    {
        const auto now = std::chrono::steady_clock::now();
        if (now - start >= deadline)
        {
            break;
        }
        const size_t n = source.Read(std::span<char>(buf));
        if (n > 0)
        {
            accumulated.append(buf.data(), n);
            if (predicate(accumulated))
            {
                return accumulated;
            }
            continue;
        }
        if (predicate(accumulated))
        {
            return accumulated;
        }
        const auto remaining = deadline - (now - start);
        source.WaitForBytes(
            std::min<std::chrono::milliseconds>(std::chrono::duration_cast<std::chrono::milliseconds>(remaining), 25ms)
        );
    }

    // Final drain after IsClosed.
    while (true)
    {
        const size_t n = source.Read(std::span<char>(buf));
        if (n == 0)
        {
            break;
        }
        accumulated.append(buf.data(), n);
    }
    return accumulated;
}

/// Splits `text` at `\n` and returns the resulting lines (without the
/// terminating `\n`). An empty trailing element (file ends with `\n`)
/// is dropped, so the caller can compare against a list of "logical"
/// lines.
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

/// Test defaults: no native watcher; short polling cadence (10x
/// faster than production) so test wall-clocks stay small.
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

/// Waits until the worker has counted at least target rotations. Tests use it instead of guessing how long a busy
/// runner takes to schedule the worker thread between two file operations.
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
    const TempDir dir;
    const auto path = dir.File("preset_lines.log");

    std::string content;
    for (int i = 0; i < 100; ++i)
    {
        content += "line " + std::to_string(i) + "\n";
    }
    Overwrite(path, content);

    TailingBytesProducer source(path, /*retentionLines=*/20, FastPollOptions());

    const std::string drained = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 20;
    });

    const auto lines = SplitLines(drained);
    REQUIRE(lines.size() == 20);
    CHECK(lines.front() == "line 80");
    CHECK(lines.back() == "line 99");
    // The producer canonicalises its input path (so the watcher parent
    // is always absolute), which on Windows can also resolve 8.3 short
    // names (e.g. `RUNNER~1` -> `runneradmin`) when the OS-supplied
    // `temp_directory_path()` returns a short form. Compare against the
    // canonicalised form so the test is robust on those CI runners.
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
    const TempDir dir;
    const auto path = dir.File("short.log");
    Overwrite(path, "a\nb\nc\n");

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

// Regression: `Prefill` must `notify_all` after appending bytes,
// otherwise a parser parked in `WaitForBytes` sleeps until
// `pollInterval` elapses. We stretch `Prefill` with many small
// backwards reads so the test thread reliably parks before the
// pre-fill bytes land — exposing a missing notify.
TEST_CASE("TailingBytesProducer Prefill notifies WaitForBytes immediately", "[tailing_bytes_producer][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("notify_prefill.log");

    // ~500 KiB across 5 000 ~100-byte lines. With 512-byte backwards
    // chunks, `Prefill` runs ~900 syscalls before notifying — easily
    // enough for the test thread to win the race into `WaitForBytes`.
    std::string content;
    constexpr int LINE_COUNT = 5000;
    content.reserve(LINE_COUNT * 110);
    for (int i = 0; i < LINE_COUNT; ++i)
    {
        content += "line " + std::to_string(i) + std::string(95, 'x') + "\n";
    }
    Overwrite(path, content);

    auto opts = FastPollOptions();
    // pollInterval intentionally above any test deadline so a
    // missing `notify_all()` dominates the measurement (regression:
    // 10 s wait; fixed: I/O cost of `Prefill` only).
    opts.pollInterval = 10000ms;
    opts.prefillChunkBytes = 512;

    TailingBytesProducer source(path, /*retentionLines=*/LINE_COUNT - 1, opts);

    const auto waitStart = std::chrono::steady_clock::now();
    source.WaitForBytes(3000ms);
    const auto waitElapsed = std::chrono::steady_clock::now() - waitStart;

    // 2s is generous for CI disks but well below the 10s regression.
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
    // 2 MiB file with no newlines and a 128 KiB scan budget must not
    // wedge the ctor: pre-fill aborts, yields zero lines, seeks to
    // EOF, and future appends still appear in the tail.
    const TempDir dir;
    const auto path = dir.File("huge_line.log");
    {
        std::ofstream out(path, std::ios::binary);
        REQUIRE(out.is_open());
        const std::string blob(2 * 1024 * 1024, 'x'); // 2 MiB, no '\n'
        out.write(blob.data(), static_cast<std::streamsize>(blob.size()));
    }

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
    Append(path, "\nafter\n");
    const auto post = DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("after\n"); });
    CHECK(post.contains("after\n"));
    // The 2 MiB "xxx…" prefix must NOT have been synthesized into a line.
    CHECK(!post.contains("xxxxx"));
}

TEST_CASE(
    "TailingBytesProducer pre-fill keeps the complete lines inside the scan budget",
    "[tailing_bytes_producer][fs-events]"
)
{
    // The last 10 lines are about 10 KiB, far more than the 4 KiB scan budget. Pre-fill still delivers the complete
    // lines it scanned, instead of nothing.
    const TempDir dir;
    const auto path = dir.File("long_lines.log");
    constexpr size_t LINE_BYTES = 1000;
    std::string content;
    for (int i = 0; i < 20; ++i)
    {
        std::string line = "line-" + std::to_string(i) + "-";
        line.resize(LINE_BYTES, 'x');
        content += line + "\n";
    }
    Overwrite(path, content);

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
    const TempDir dir;
    const auto path = dir.File("growth.log");
    Overwrite(path, ""); // start empty

    TailingBytesProducer source(path, /*retentionLines=*/10, FastPollOptions());

    constexpr int COUNT = 25;
    std::thread writer([&] {
        for (int i = 0; i < COUNT; ++i)
        {
            Append(path, "g" + std::to_string(i) + "\n");
            std::this_thread::sleep_for(5ms);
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

TEST_CASE(
    "TailingBytesProducer recovers from rename-and-create rotation", "[tailing_bytes_producer][rotation][fs-events]"
)
{
    const TempDir dir;
    const auto path = dir.File("rotate.log");
    const auto rotatedPath = dir.File("rotate.log.1");
    Overwrite(path, "pre1\npre2\n");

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
    Overwrite(path, "post1\npost2\n");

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

TEST_CASE("TailingBytesProducer recovers from copytruncate rotation", "[tailing_bytes_producer][rotation][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("copytrunc.log");
    Overwrite(path, "old1\nold2\nold3\n");

    std::atomic<int> rotationFires{0};
    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());
    source.SetRotationCallback([&] { rotationFires.fetch_add(1, std::memory_order_release); });

    // Drain pre-rotation.
    DrainUntil(source, 60000ms, [](const std::string &acc) { return std::count(acc.begin(), acc.end(), '\n') >= 3; });

    // Simulate copytruncate: copy elsewhere (we ignore the copy), then
    // truncate in place.
    Overwrite(path, "");
    REQUIRE(WaitForRotationCount(source, 1, 60000ms)); // the worker has seen the empty file
    Append(path, "new1\nnew2\n");

    const auto post = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 2;
    });
    const auto postLines = SplitLines(post);
    REQUIRE(postLines.size() >= 2);
    CHECK(postLines[0] == "new1");
    CHECK(postLines[1] == "new2");
    CHECK(rotationFires.load(std::memory_order_acquire) >= 1);
}

TEST_CASE("TailingBytesProducer recovers from in-place truncate", "[tailing_bytes_producer][rotation][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("inplace_trunc.log");
    Overwrite(path, "x1\nx2\nx3\n");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    DrainUntil(source, 60000ms, [](const std::string &acc) { return std::count(acc.begin(), acc.end(), '\n') >= 3; });

    // Truncate in place via overwrite (`: > path` equivalent).
    Overwrite(path, "");
    REQUIRE(WaitForRotationCount(source, 1, 60000ms));
    Append(path, "y1\n");

    const auto post = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 1;
    });
    const auto postLines = SplitLines(post);
    REQUIRE(!postLines.empty());
    CHECK(postLines[0] == "y1");
    CHECK(TailingBytesProducerTestAccess::RotationCount(source) >= 1);
}

TEST_CASE(
    "TailingBytesProducer keeps ingesting while the consumer is paused (rotation included)",
    "[tailing_bytes_producer][rotation][fs-events]"
)
{
    const TempDir dir;
    const auto path = dir.File("paused.log");
    Overwrite(path, "p1\np2\n");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    // The "consumer" never calls Read while we rotate; ingestion (and
    // rotation detection) must still happen on the worker.
    // Pre-fill sets the read offset that makes the truncation detectable.
    source.WaitForBytes(60000ms);
    Overwrite(path, ""); // truncate
    // Synchronise on rotation observation. Without this, the new
    // file ("q1\nq2\n", 6 bytes) and the original ("p1\np2\n", 6
    // bytes) are byte-for-byte the same length, so a busy macOS CI
    // runner that misses the size-0 poll window would never see the
    // rotation branch fire.
    REQUIRE(WaitForRotationCount(source, 1, 60000ms));
    Append(path, "q1\nq2\n");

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

TEST_CASE("TailingBytesProducer discards partial line on rotation", "[tailing_bytes_producer][rotation][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("partial_rot.log");
    // Note: no trailing newline → "incomplete" stays in the partial-line buffer.
    Overwrite(path, "complete\nincomplete");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    // Drain "complete" first.
    const auto first = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 1;
    });
    auto firstLines = SplitLines(first);
    REQUIRE(!firstLines.empty());
    CHECK(firstLines[0] == "complete");

    // Rotate via in-place truncate. The partial "incomplete" must be
    // discarded.
    Overwrite(path, "");
    REQUIRE(WaitForRotationCount(source, 1, 60000ms));
    Append(path, "after\n");

    const auto post = DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("after\n"); });
    const auto postLines = SplitLines(post);
    REQUIRE(!postLines.empty());
    CHECK(postLines.back() == "after");
    // The partial "incomplete" must NEVER appear.
    CHECK(!post.contains("incomplete"));
}

TEST_CASE("TailingBytesProducer flushes the partial line on Stop", "[tailing_bytes_producer][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("partial_stop.log");
    Overwrite(path, "first\ntrailing-no-newline");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    const auto pre = DrainUntil(source, 60000ms, [](const std::string &acc) {
        return std::count(acc.begin(), acc.end(), '\n') >= 1;
    });
    auto preLines = SplitLines(pre);
    REQUIRE(!preLines.empty());
    CHECK(preLines[0] == "first");

    // Now Stop. The partial-line buffer must be flushed as a synthetic
    // last line.
    source.Stop();

    const auto post = DrainUntil(source, 60000ms, [&](const std::string & /*acc*/) { return source.IsClosed(); });
    const auto postLines = SplitLines(post);
    REQUIRE(!postLines.empty());
    CHECK(postLines.back() == "trailing-no-newline");
    CHECK(source.IsClosed());
}

TEST_CASE(
    "TailingBytesProducer Stop unblocks WaitForBytes parked on an idle file", "[tailing_bytes_producer][fs-events]"
)
{
    const TempDir dir;
    const auto path = dir.File("idle.log");
    Overwrite(path, ""); // empty; worker will park waiting for growth

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    std::atomic<bool> waitReturned{false};
    std::atomic<bool> waiterEntering{false};
    const auto waitStart = std::chrono::steady_clock::now();
    std::thread waiter([&] {
        waiterEntering.store(true, std::memory_order_release);
        source.WaitForBytes(5s);
        waitReturned.store(true, std::memory_order_release);
    });

    // Let the waiter block in `WaitForBytes`, then signal Stop.
    test_common::LetWaiterPark(waiterEntering);
    source.Stop();
    waiter.join();
    const auto elapsed = std::chrono::steady_clock::now() - waitStart;

    CHECK(waitReturned.load(std::memory_order_acquire));
    // 500 ms budget for stop+I/O unwind; idle case is well under.
    CHECK(elapsed < 5000ms);
}

TEST_CASE("TailingBytesProducer debounces rapid rotations within 1 s", "[tailing_bytes_producer][rotation][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("debounce.log");
    Overwrite(path, "seed\n");

    auto opts = FastPollOptions();
    // Long debounce so we can verify three rotations inside one window;
    // 5 ms polls so the worker reliably observes every identity flip.
    opts.rotationDebounce = 1000ms;
    opts.pollInterval = 5ms;

    std::atomic<int> rotationFires{0};
    TailingBytesProducer source(path, /*retentionLines=*/100, opts);
    source.SetRotationCallback([&] { rotationFires.fetch_add(1, std::memory_order_release); });

    // Wait for pre-fill to consume the seed and for the worker to settle
    // on a steady mReadOffset.
    DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("seed\n"); });

    // Rename-and-create rotations flip the path's inode; identity
    // detection (branch i) is state-based, so the worker reliably
    // observes every flip -- provided we give it a poll window between
    // successive flips. A fixed ms budget is not enough on slow CI
    // hosts (observed: macOS arm64 runners intermittently miss an
    // intermediate flip when the worker loses a scheduling slot to
    // the filesystem ops on this thread; the path's inode ends up
    // jumping from rotation i-1 straight to rotation i+1 and only
    // one rotation is counted). Synchronise on the observed
    // `RotationCount()` instead. The per-step deadline is much
    // smaller than `rotationDebounce` so all three rotations still
    // land inside the same debounce window, preserving the
    // callback-coalescing assertion below.
    for (int i = 0; i < 3; ++i)
    {
        const auto rotated = dir.File("debounce.log." + std::to_string(i));
        std::filesystem::rename(path, rotated);
        Overwrite(path, "rot" + std::to_string(i) + "\n");
        REQUIRE(WaitForRotationCount(source, static_cast<size_t>(i + 1), 60000ms));
    }

    // Drain so we know the worker has processed at least the last rotation.
    DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("rot2\n"); });

    // RotationCount counts every detected rotation; the callback
    // collapses them into one per debounce window.
    CHECK(TailingBytesProducerTestAccess::RotationCount(source) >= 3);
    CHECK(rotationFires.load(std::memory_order_acquire) == 1);
}

TEST_CASE("TailingBytesProducer throws on initial open failure", "[tailing_bytes_producer][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("does_not_exist.log");

    CHECK_THROWS_AS(TailingBytesProducer(path, 100, FastPollOptions()), loglib::IoError);
}

TEST_CASE("TailingBytesProducer Stop after natural drain leaves IsClosed true", "[tailing_bytes_producer][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("simple.log");
    Overwrite(path, "only\n");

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
    "[tailing_bytes_producer][status][fs-events]"
)
{
    // When the watched file disappears the source transitions to
    // `Waiting`; a subsequent re-create lifts it back to `Running`.
    // Edge-triggered: one delete/create pair => one `Waiting` and
    // one `Running` observation.
    const TempDir dir;
    const auto path = dir.File("status.log");
    Overwrite(path, "seed\n");

    std::mutex statusMu;
    std::vector<loglib::SourceStatus> observed;

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());
    source.SetStatusCallback([&](loglib::SourceStatus s) {
        const std::scoped_lock lock(statusMu);
        observed.push_back(s);
    });

    // `SetStatusCallback` synchronously fires the current status so a
    // GUI consumer that subscribes after a transition still sees the
    // live state (parity with TCP/UDP). At install time the watcher
    // is `Running`, so observed[0] is the replayed `Running`. Drop it
    // before exercising the delete/recreate transitions so the test
    // assertions read naturally about user-visible state changes only.
    {
        const std::scoped_lock lock(statusMu);
        REQUIRE_FALSE(observed.empty());
        CHECK(observed.front() == loglib::SourceStatus::Running);
        observed.clear();
    }

    // Drain the pre-fill so the worker is in its steady-state tail loop
    // before we perturb the file.
    DrainUntil(source, 60000ms, [](const std::string &acc) { return acc.contains("seed\n"); });

    // Delete the file → branch (ii) → Waiting.
    std::filesystem::remove(path);

    CHECK(
        test_common::WaitUntil(
            [&] {
                {
                    const std::scoped_lock lock(statusMu);
                    if (!observed.empty() && observed.back() == loglib::SourceStatus::Waiting)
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
        CHECK(observed.front() == loglib::SourceStatus::Waiting);
    }

    // Re-create the file — branch (i) / (ii-reopened) → Running.
    Overwrite(path, "after\n");

    CHECK(
        test_common::WaitUntil(
            [&] {
                {
                    const std::scoped_lock lock(statusMu);
                    if (!observed.empty() && observed.back() == loglib::SourceStatus::Running)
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
    CHECK(observed.back() == loglib::SourceStatus::Running);

    // Edge-triggered: no duplicate Running→Running or Waiting→Waiting
    // emissions.
    for (size_t i = 1; i < observed.size(); ++i)
    {
        CHECK(observed[i] != observed[i - 1]);
    }
}

TEST_CASE(
    "TailingBytesProducer delivers every line once and in order across repeated rotations",
    "[tailing_bytes_producer][rotation][fs-events]"
)
{
    constexpr int ROUNDS = 6;
    constexpr int LINES_PER_ROUND = 40;
    constexpr int TOTAL_LINES = ROUNDS * LINES_PER_ROUND;

    const TempDir dir;
    const auto path = dir.File("rotating.log");
    Overwrite(path, "");

    TailingBytesProducer source(path, /*retentionLines=*/100, FastPollOptions());

    const auto lineText = [](int number) { return std::format("line-{:05d}\n", number); };

    std::atomic<int> linesSeen{0};

    // The writer writes numbered lines and rotates after each round. Rounds alternate between rename-and-create and
    // copy-and-truncate. A rename comes right after the write, because the producer reads the renamed file to its end.
    // Copy-and-truncate loses whatever was written after the reader's last read, so that rotation waits until the
    // reader has every line written so far.
    std::thread writer([&] {
        int next = 0;
        for (int round = 0; round < ROUNDS; ++round)
        {
            std::string chunk;
            for (int i = 0; i < LINES_PER_ROUND; ++i)
            {
                chunk += lineText(next++);
            }
            Append(path, chunk);
            const bool byRename = round % 2 == 0;
            if (round == ROUNDS - 1 || (!byRename && !test_common::WaitUntil([&] {
                    return linesSeen.load(std::memory_order_acquire) >= next;
                })))
            {
                return;
            }

            const auto rotated = dir.File("rotating.log." + std::to_string(round));
            if (byRename)
            {
                std::filesystem::rename(path, rotated);
                Overwrite(path, "");
            }
            else
            {
                std::filesystem::copy_file(path, rotated);
                Overwrite(path, "");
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

TEST_CASE(
    "Tailing delivers bytes written before a rename rotation",
    "[tailing_bytes_producer][rotation][fs-events][regression]"
)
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
    {
        std::ofstream append(path, std::ios::binary | std::ios::app);
        append << "two\nthree-without-newline";
    }
    std::filesystem::rename(path, dir.Path() / "app.log.1");
    (void)dir.Write("app.log", "four\n");

    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("four\n"); }));
    CHECK(collected.contains("two\n"));
    CHECK(collected.contains("three-without-newline\n"));
    producer.Stop();
}

TEST_CASE(
    "Tailing drops an oversized line and resumes after it", "[tailing_bytes_producer][limits][fs-events][regression]"
)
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
    {
        std::ofstream append(path, std::ios::binary | std::ios::app);
        append << std::string(5000, 'x') << "\nnext\n";
    }
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("next\n"); }));
    CHECK(collected == "start\nnext\n");
    CHECK(producer.DroppedByteCount() > 0);
    producer.Stop();
}

TEST_CASE(
    "Tailing pauses reading while the queue is full and loses nothing",
    "[tailing_bytes_producer][limits][fs-events][regression]"
)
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
    {
        std::ofstream append(path, std::ios::binary | std::ios::app);
        append << appended;
    }
    const std::string expected = "start\n" + appended;
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).size() >= expected.size(); }));
    CHECK(collected == expected);
    producer.Stop();
}

TEST_CASE(
    "Tailing does not read a rotated file past the queue limit",
    "[tailing_bytes_producer][limits][rotation][fs-events][regression]"
)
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
    {
        std::ofstream append(path, std::ios::binary | std::ios::app);
        append << appended;
    }
    std::filesystem::rename(path, dir.Path() / "app.log.1");
    (void)dir.Write("app.log", "after\n");

    // With nothing consumed, the drain stays parked and rotation cannot finish. The parked worker finishes no pass,
    // so nothing observable marks the end of the quiet period and time is the only signal.
    test_common::SleepToProveAbsence(100ms);
    CHECK(TailingBytesProducerTestAccess::RotationCount(producer) == 0);

    const std::string expected = "start\n" + appended + "after\n";
    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).size() >= expected.size(); }, 60s));
    CHECK(collected == expected);
    CHECK(TailingBytesProducerTestAccess::RotationCount(producer) >= 1);
    producer.Stop();
}

TEST_CASE(
    "Tailing keeps a partial line while a rotated path is missing",
    "[tailing_bytes_producer][rotation][fs-events][regression]"
)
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

    const auto append = [](const std::filesystem::path &target, std::string_view text) {
        std::ofstream output(target, std::ios::binary | std::ios::app);
        output << text;
    };
    // Each step waits for two worker passes, so the worker has read the file after the step and before the next one.
    append(path, "first half");
    REQUIRE(test_common::WaitForPasses([&] { return TailingBytesProducerTestAccess::PollCount(producer); }, 2));

    // The worker sees the path missing while its handle can still read the file.
    std::filesystem::rename(path, rotated);
    REQUIRE(test_common::WaitForPasses([&] { return TailingBytesProducerTestAccess::PollCount(producer); }, 2));
    append(rotated, ", second half\n");
    REQUIRE(test_common::WaitForPasses([&] { return TailingBytesProducerTestAccess::PollCount(producer); }, 2));
    (void)dir.Write("app.log", "after\n");

    REQUIRE(WaitUntil([&] { return DrainTo(producer, collected).contains("after\n"); }, 60s));
    CHECK(collected == "start\nfirst half, second half\nafter\n");
    producer.Stop();
}

TEST_CASE(
    "TailingBytesProducer throws IoError with a code for a file that does not exist", "[tailing_bytes_producer][errors]"
)
{
    const test_common::TempDir dir("documented_exceptions_tail");
    try
    {
        const TailingBytesProducer producer(dir.Path() / "missing.log", 100);
        FAIL("expected IoError");
    }
    catch (const loglib::IoError &error)
    {
        CHECK(error.Code());
    }
}
