#include <loglib_test/format_specs.hpp>
#include <loglib_test/sinks.hpp>

/**
 * Stopping a followed file has to reach the parser worker quickly, whether it waits for data or is decoding a large
 * batch. The tests run the whole chain from producer to sink, where the stop token is passed on.
 */

#include <loglib/core/key_index.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/internal/tailing_bytes_producer_test_access.hpp>
#include <loglib/input/tailing_bytes_producer.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>

#include <test_common/temp_dir.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <utility>

using namespace loglib;
using namespace loglib_test;

using namespace std::chrono_literals;

namespace
{

/** The most a Stop may take. It guards a Stop that blocks, so it is far above the normal time and is no speed claim. */
constexpr std::chrono::seconds STOP_DEADLINE{10};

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

/** A worker that waits for data has to return when the producer stops. */
TEST_CASE("Stream Stop teardown unblocks a worker parked in WaitForBytes", "[stream_stop_teardown][fs-events]")
{
    const test_common::TempDir dir("stop_teardown");
    const auto path = dir.Path() / "idle.log";
    // Start with one line so the parser drains pre-fill, then parks.
    test_common::AppendFile(path, "{\"a\":1}\n");

    auto producer = std::make_unique<TailingBytesProducer>(path, /*retentionLines=*/100, TestOptions());
    TailingBytesProducer *producerPtr = producer.get();
    const auto streamSource = std::make_unique<StreamLineSource>(path);
    StreamLineSource *streamPtr = streamSource.get();

    CountingSink sink;
    StopSource stopSource;
    ParserOptions options;
    options.stopToken = stopSource.GetToken();

    // The parser runs on its own thread, as in the application.
    const FormatSpec format = JsonSpec();
    std::thread worker([&] { ParseStream(*producer, *streamPtr, format, sink, options); });

    // The worker reads the pre-fill and then waits for data, the usual state of an idle stream. Two passes of the
    // producer mean that the pre-fill is queued and the parser has had it to read.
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

/** The parser checks the stop token at every line, so a worker inside a large batch stops after at most one more line.
 */
TEST_CASE("Stream Stop teardown stops a mid-decode worker", "[stream_stop_teardown][fs-events]")
{
    const test_common::TempDir dir("stop_teardown");
    const auto path = dir.Path() / "buffered.log";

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
        test_common::AppendFile(path, blob);
    }

    auto producer = std::make_unique<TailingBytesProducer>(path, /*retentionLines=*/2000, TestOptions());
    TailingBytesProducer *producerPtr = producer.get();
    const auto streamSource = std::make_unique<StreamLineSource>(path);
    StreamLineSource *streamPtr = streamSource.get();

    CountingSink sink;
    StopSource stopSource;
    ParserOptions options;
    options.stopToken = stopSource.GetToken();

    const FormatSpec format = JsonSpec();
    std::thread worker([&] { ParseStream(*producer, *streamPtr, format, sink, options); });

    // Stop ASAP so we hit the worker mid-decode.
    const auto stopStart = std::chrono::steady_clock::now();
    producerPtr->Stop();
    stopSource.RequestStop();
    worker.join();
    const auto elapsed = std::chrono::steady_clock::now() - stopStart;

    CHECK(sink.finished.load(std::memory_order_acquire));
    INFO(
        "Mid-decode Stop teardown elapsed: " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count()
                                             << " ms; consumed batches=" << sink.batches.load()
                                             << " rows=" << sink.rows.load()
    );
    CHECK(elapsed < STOP_DEADLINE);
}
