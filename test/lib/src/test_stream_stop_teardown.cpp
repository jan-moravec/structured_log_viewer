#include "common.hpp"
// Stop-teardown coverage for `TailingBytesProducer` +
// `loglib::ParseFile`. Stop must reach the parser worker quickly, both for an
// idle source and for a worker mid-decode of a 100 KiB buffered batch.
//
// These tests drive the full source -> parser -> sink chain so any
// regression in the parser stop-token plumbing surfaces here.

#include <loglib/core/key_index.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/ingest/internal/tailing_bytes_producer_test_access.hpp>
#include <loglib/ingest/tailing_bytes_producer.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>

#include <memory>

#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <utility>

using loglib::KeyIndex;
using loglib::ParserOptions;
using loglib::ParseSink;
using loglib::RowBatch;
using loglib::StopSource;
using loglib::StreamLineSource;
using loglib::TailingBytesProducer;
using namespace std::chrono_literals;

namespace
{

/// The most a Stop may take. It guards a Stop that blocks, so it is far above the normal time and is no speed claim.
constexpr std::chrono::seconds STOP_DEADLINE{10};

class TempDir
{
public:
    TempDir()
    {
        auto base = std::filesystem::temp_directory_path();
        std::random_device rd;
        std::mt19937_64 gen(rd());
        const uint64_t suffix = gen();
        mPath = base / ("loglib_stop_teardown_" + std::to_string(suffix));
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

private:
    std::filesystem::path mPath;
};

void Append(const std::filesystem::path &path, std::string_view text)
{
    std::ofstream out(path, std::ios::binary | std::ios::app);
    REQUIRE(out.is_open());
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
}

/// Counts batches and reports `OnFinished` so we can assert clean exit.
/// (Library tests don't link Qt, so `QtStreamingLogSink` isn't available.)
struct CountingSink final : ParseSink
{
    KeyIndex keys;
    std::atomic<size_t> batchCount{0};
    std::atomic<bool> started{false};
    std::atomic<size_t> rowCount{0};
    std::atomic<bool> finished{false};
    std::atomic<bool> finishedCancelled{false};

    KeyIndex &Keys() override
    {
        return keys;
    }
    void OnStarted() override
    {
        started.store(true, std::memory_order_release);
    }
    void OnBatch(RowBatch batch) override
    {
        rowCount.fetch_add(batch.lines.size(), std::memory_order_relaxed);
        batchCount.fetch_add(1, std::memory_order_relaxed);
    }
    void OnFinished(bool cancelled) override
    {
        finishedCancelled.store(cancelled, std::memory_order_release);
        finished.store(true, std::memory_order_release);
    }
};

TailingBytesProducer::Options TestOptions()
{
    TailingBytesProducer::Options options;
    options.disableNativeWatcher = true;
    options.pollInterval = 25ms;
    options.rotationDebounce = 250ms;
    options.readChunkBytes = 64 * 1024;
    options.prefillChunkBytes = 64 * 1024;
    return options;
}

} // namespace

// A worker parked in `WaitForBytes` on an idle producer must observe
// `BytesProducer::Stop()` and unwind. The timed window covers Stop() ->
// RequestStop() -> thread join -> OnFinished.
TEST_CASE("Stream Stop teardown unblocks a worker parked in WaitForBytes", "[stream_stop_teardown][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("idle.log");
    // Start with one line so the parser drains pre-fill, then parks.
    Append(path, "{\"a\":1}\n");

    auto producer = std::make_unique<TailingBytesProducer>(path, /*retentionLines=*/100, TestOptions());
    TailingBytesProducer *producerPtr = producer.get();
    const auto streamSource = std::make_unique<StreamLineSource>(path);
    StreamLineSource *streamPtr = streamSource.get();

    CountingSink sink;
    StopSource stopSource;
    ParserOptions options;
    options.stopToken = stopSource.GetToken();

    // Drive the parser worker on a dedicated thread (mirrors
    // `LogModel::BeginStreaming`'s `QtConcurrent::run` without Qt).
    const loglib::FormatSpec format = JsonSpec();
    std::thread worker([&] { ParseStream(*producer, *streamPtr, format, sink, std::move(options)); });

    // Let the worker drain pre-fill and park in WaitForBytes so we measure the typical idle path (Stop is correct
    // either way). Two passes of the producer mean its pre-fill is queued and the parser has had them to read.
    REQUIRE(test_common::WaitUntil([&] { return sink.started.load(std::memory_order_acquire); }));
    REQUIRE(
        test_common::WaitForPasses(
            [&] { return loglib::internal::TailingBytesProducerTestAccess::PollCount(*producerPtr); }, 2
        )
    );

    const auto stopStart = std::chrono::steady_clock::now();
    producerPtr->Stop();
    stopSource.RequestStop();
    worker.join();
    const auto elapsed = std::chrono::steady_clock::now() - stopStart;

    CHECK(sink.finished.load(std::memory_order_acquire));
    INFO("Stop teardown elapsed: " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms");
    CHECK(elapsed < STOP_DEADLINE);
}

// A worker mid-decoding a 100 KiB buffered batch must still observe
// Stop. The parser checks the stop-token at every line
// boundary, so worst case is one line decode plus Stop-then-join.
TEST_CASE("Stream Stop teardown stops a mid-decode worker", "[stream_stop_teardown][fs-events]")
{
    const TempDir dir;
    const auto path = dir.File("buffered.log");

    // ~100 KiB buffered batch: 1500 lines x ~70 bytes each.
    constexpr int LINE_COUNT = 1500;
    {
        std::string blob;
        blob.reserve(100 * 1024);
        for (int i = 0; i < LINE_COUNT; ++i)
        {
            blob += "{\"i\":" + std::to_string(i) + R"(,"msg":"line )";
            blob += std::to_string(i);
            blob += " padding padding padding\"}\n";
        }
        Append(path, blob);
    }

    auto producer = std::make_unique<TailingBytesProducer>(path, /*retentionLines=*/2000, TestOptions());
    TailingBytesProducer *producerPtr = producer.get();
    const auto streamSource = std::make_unique<StreamLineSource>(path);
    StreamLineSource *streamPtr = streamSource.get();

    CountingSink sink;
    StopSource stopSource;
    ParserOptions options;
    options.stopToken = stopSource.GetToken();

    const loglib::FormatSpec format = JsonSpec();
    std::thread worker([&] { ParseStream(*producer, *streamPtr, format, sink, std::move(options)); });

    // Stop ASAP so we hit the worker mid-decode. Waiting for OnStarted means we do not measure setup time.
    REQUIRE(test_common::WaitUntil([&] { return sink.started.load(std::memory_order_acquire); }));

    const auto stopStart = std::chrono::steady_clock::now();
    producerPtr->Stop();
    stopSource.RequestStop();
    worker.join();
    const auto elapsed = std::chrono::steady_clock::now() - stopStart;

    CHECK(sink.finished.load(std::memory_order_acquire));
    INFO(
        "Mid-decode Stop teardown elapsed: " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
                                             << " ms; consumed batches=" << sink.batchCount.load()
                                             << " rows=" << sink.rowCount.load()
    );
    CHECK(elapsed < STOP_DEADLINE);
}
