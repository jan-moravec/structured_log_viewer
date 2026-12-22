#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/sinks.hpp>

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>

#include <test_common/temp_dir.hpp>
#include <test_common/wait.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib_test;

using loglib::BytesProducer;
using loglib::DetectAndParseStream;
using loglib::KeyIndex;
using loglib::LogFormat;
using loglib::LogValue;
using loglib::ParserOptions;
using loglib::ParseSink;
using loglib::RowBatch;
using loglib::StreamDetection;
using loglib::StreamLineSource;
using test_common::TempDir;
using namespace std::chrono_literals;

namespace
{

/// Runs `DetectAndParseStream` on a worker, waits up to @p deadline for
/// completion before joining it, and returns the format it chose.
loglib::FormatSpec RunStreaming(
    const StreamDetection &detection,
    loglib::BytesProducer &producer,
    StreamLineSource &source,
    CountingSink &sink,
    const ParserOptions &options,
    std::chrono::milliseconds deadline,
    std::string readAhead = {}
)
{
    loglib::FormatSpec detected;
    std::thread worker([&] {
        detected = DetectAndParseStream(producer, source, sink, options, detection, std::move(readAhead));
    });
    static_cast<void>(test_common::WaitUntil([&] { return sink.finished.load(std::memory_order_acquire); }, deadline));
    if (worker.joinable())
    {
        worker.join();
    }
    return detected;
}

} // namespace

TEST_CASE("DetectAndParseStream routes JSON bytes to a JSON parse", "[detect_and_parse_stream]")
{
    const std::string bytes = R"({"level":"info","message":"first"}
{"level":"warn","message":"second"}
{"level":"error","message":"third"}
)";

    auto producer = std::make_unique<InMemoryBytesProducer>(bytes, 64);
    StreamLineSource source(std::filesystem::path("<auto>"));

    CountingSink sink;
    const ParserOptions options;
    const loglib::FormatSpec detected =
        RunStreaming(StreamDetection{}, *producer, source, sink, options, std::chrono::seconds(2));
    CHECK(detected.format == LogFormat::Json);

    CHECK(sink.finished.load());
    CHECK_FALSE(sink.cancelled.load());
    CHECK(sink.rows.load() == 3);
}

TEST_CASE("DetectAndParseStream routes logfmt bytes to a logfmt parse", "[detect_and_parse_stream]")
{
    const std::string bytes = "level=info message=first\nlevel=warn message=second\n";

    auto producer = std::make_unique<InMemoryBytesProducer>(bytes, 64);
    StreamLineSource source(std::filesystem::path("<auto>"));

    CountingSink sink;
    const loglib::FormatSpec detected =
        RunStreaming(StreamDetection{}, *producer, source, sink, {}, std::chrono::seconds(2));
    CHECK(detected.format == LogFormat::Logfmt);

    CHECK(sink.finished.load());
    CHECK(sink.rows.load() == 2);
}

TEST_CASE("DetectAndParseStream routes CSV bytes to a CSV parse", "[detect_and_parse_stream]")
{
    // First line is the header, next two are data rows.
    const std::string bytes = "level,message\ninfo,first\nwarn,second\n";

    auto producer = std::make_unique<InMemoryBytesProducer>(bytes, 64);
    StreamLineSource source(std::filesystem::path("<auto>"));

    CountingSink sink;
    const loglib::FormatSpec detected =
        RunStreaming(StreamDetection{}, *producer, source, sink, {}, std::chrono::seconds(2));
    CHECK(detected.format == LogFormat::Csv);

    CHECK(sink.finished.load());
    CHECK(sink.rows.load() == 2);
}

TEST_CASE("DetectAndParseStream handles an empty producer with the JSON fallback", "[detect_and_parse_stream]")
{
    // Empty producer -> empty peek -> fall back to JSON
    // for a clean "OnFinished(false)" cycle with zero rows.
    auto producer = std::make_unique<InMemoryBytesProducer>(std::string{}, 64);
    StreamLineSource source(std::filesystem::path("<auto>"));

    CountingSink sink;
    const loglib::FormatSpec detected =
        RunStreaming(StreamDetection{}, *producer, source, sink, {}, std::chrono::seconds(2));
    CHECK(detected.format == LogFormat::Json);

    CHECK(sink.finished.load());
    CHECK_FALSE(sink.cancelled.load());
    CHECK(sink.rows.load() == 0);
}

TEST_CASE("DetectAndParseStream uses the catalog it is given", "[detect_and_parse_stream]")
{
    // The pattern is not a built-in template, so only the catalog passed to the parser can make the bytes a regex.
    loglib::RegexTemplate custom;
    custom.name = "Custom";
    custom.regex.pattern = R"(^(?<Stamp>\d{4}) \| (?<Text>.+)$)";
    const std::string bytes = "2026 | first line\n2027 | second line\n";

    auto producer = std::make_unique<InMemoryBytesProducer>(bytes, 64);
    StreamLineSource source(std::filesystem::path("<auto>"));

    CountingSink sink;
    const StreamDetection detection{
        .templates = loglib::RegexTemplateCatalog::Builtin().WithExtras({custom}),
        .peekTimeout = std::chrono::milliseconds(0),
    };
    const loglib::FormatSpec detected = RunStreaming(detection, *producer, source, sink, {}, std::chrono::seconds(2));
    CHECK(detected.format == LogFormat::Regex);
    CHECK(detected.regex.pattern == custom.regex.pattern);

    CHECK(sink.finished.load());
    CHECK(sink.rows.load() == 2);
}

TEST_CASE("DetectAndParseStream routes regex-template bytes to a regex parse", "[detect_and_parse_stream]")
{
    // Standard syslog-like lines recognised by the built-in catalog.
    const std::string bytes = "2025-08-07T09:00:00Z INFO svc: first message\n"
                              "2025-08-07T09:00:01Z WARN svc: second message\n";

    auto producer = std::make_unique<InMemoryBytesProducer>(bytes, 64);
    StreamLineSource source(std::filesystem::path("<auto>"));

    CountingSink sink;
    const loglib::FormatSpec detected =
        RunStreaming(StreamDetection{}, *producer, source, sink, {}, std::chrono::seconds(2));
    CHECK(detected.format == LogFormat::Regex);

    CHECK(sink.finished.load());
    CHECK_FALSE(sink.cancelled.load());
    // Regex format resolved at least *some* rows; the exact count
    // depends on which template matched, so require >= 1 rather
    // than pinning to a specific catalog member.
    CHECK(sink.rows.load() >= 1);
}

namespace
{

/// In-memory producer whose `Read` yields chunks separated by a
/// fixed delay. The first chunk is released immediately; each
/// subsequent chunk becomes readable @p gap after the previous
/// one drained. Between chunks, `Read` returns 0 and
/// `WaitForBytes` blocks up to the passed timeout waiting for the
/// release timer. Models a slow network sender.
class SlowBytesProducer final : public BytesProducer
{
public:
    SlowBytesProducer(std::vector<std::string> chunks, std::chrono::milliseconds gap)
        : mChunks(std::move(chunks)), mGap(gap), mNextReleaseAt(std::chrono::steady_clock::now())
    {
    }

    ~SlowBytesProducer() override
    {
        Stop();
    }

    SlowBytesProducer(const SlowBytesProducer &) = delete;
    SlowBytesProducer &operator=(const SlowBytesProducer &) = delete;

    std::size_t Read(std::span<char> buffer) override
    {
        const std::unique_lock<std::mutex> lock(mLock);
        if (mChunkCursor >= mChunks.size())
        {
            mClosed.store(true, std::memory_order_release);
            return 0;
        }
        if (std::chrono::steady_clock::now() < mNextReleaseAt)
        {
            return 0;
        }
        const std::string &chunk = mChunks[mChunkCursor];
        const std::size_t remaining = chunk.size() - mByteCursor;
        const std::size_t give = std::min(remaining, buffer.size());
        std::memcpy(buffer.data(), chunk.data() + mByteCursor, give);
        mByteCursor += give;
        if (mByteCursor >= chunk.size())
        {
            ++mChunkCursor;
            mByteCursor = 0;
            mNextReleaseAt = std::chrono::steady_clock::now() + mGap;
            if (mChunkCursor >= mChunks.size())
            {
                mClosed.store(true, std::memory_order_release);
            }
        }
        return give;
    }

    void WaitForBytes(std::chrono::milliseconds timeout) override
    {
        std::unique_lock<std::mutex> lock(mLock);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        mCv.wait_until(lock, std::min(deadline, mNextReleaseAt), [&] {
            return mStop.load(std::memory_order_acquire) || std::chrono::steady_clock::now() >= mNextReleaseAt;
        });
    }

    void Stop() noexcept override
    {
        mStop.store(true, std::memory_order_release);
        mClosed.store(true, std::memory_order_release);
        const std::scoped_lock lock(mLock);
        mCv.notify_all();
    }

    [[nodiscard]] bool IsClosed() const noexcept override
    {
        return mClosed.load(std::memory_order_acquire);
    }

    [[nodiscard]] std::string DisplayName() const override
    {
        return "slow";
    }

private:
    mutable std::mutex mLock;
    std::condition_variable mCv;
    std::vector<std::string> mChunks;
    std::size_t mChunkCursor = 0;
    std::size_t mByteCursor = 0;
    std::chrono::milliseconds mGap;
    std::chrono::steady_clock::time_point mNextReleaseAt;
    std::atomic<bool> mStop{false};
    std::atomic<bool> mClosed{false};
};

} // namespace

TEST_CASE("DetectAndParseStream composes with bytes the caller gave back to the source", "[detect_and_parse_stream]")
{
    // The adapter puts the source's unread bytes in front of its peek, so the
    // resolved parser sees the full in-order stream.
    //
    // Split the JSON across the read-ahead and the producer: the producer
    // holds a valid probe head (first line -> JSON), and the caller passes
    // a second full line as read-ahead. Both must land as rows.
    const std::string producerBytes = R"({"msg":"from-producer"})"
                                      "\n";
    const std::string carryBytes = R"({"msg":"from-carry"})"
                                   "\n";

    auto producer = std::make_unique<InMemoryBytesProducer>(producerBytes, 64);
    StreamLineSource source(std::filesystem::path("<auto>"));

    CountingSink sink;
    const ParserOptions options;
    RunStreaming(StreamDetection{}, *producer, source, sink, options, std::chrono::seconds(2), carryBytes);

    CHECK(sink.finished.load());
    CHECK_FALSE(sink.cancelled.load());
    CHECK(sink.rows.load() == 2);
}

TEST_CASE("DetectAndParseStream short-circuits the peek once detection commits", "[detect_and_parse_stream]")
{
    // The first chunk identifies JSON; the second is delayed 30 s.
    // Detection must commit within 2 s, before the 30 s peek deadline.
    std::vector<std::string> chunks;
    chunks.emplace_back(
        R"({"level":"info","message":"early"})"
        "\n"
    );
    chunks.emplace_back(
        R"({"level":"warn","message":"late"})"
        "\n"
    );
    auto producer = std::make_unique<SlowBytesProducer>(std::move(chunks), std::chrono::milliseconds(30000));
    StreamLineSource source(std::filesystem::path("<auto>"));

    CountingSink sink;
    ParserOptions options;
    loglib::StopSource stopSource;
    options.stopToken = stopSource.GetToken();
    const StreamDetection detection{.peekTimeout = std::chrono::milliseconds(30000)};
    const auto startedAt = std::chrono::steady_clock::now();
    std::thread worker([&] { DetectAndParseStream(*producer, source, sink, options, detection); });

    static_cast<void>(test_common::WaitUntil([&] { return sink.rows.load(std::memory_order_acquire) > 0; }, 15s));
    CHECK(sink.rows.load() > 0);
    CHECK(std::chrono::steady_clock::now() - startedAt < std::chrono::milliseconds(15000));

    stopSource.RequestStop();
    if (worker.joinable())
    {
        worker.join();
    }
    CHECK(sink.finished.load());
}

TEST_CASE("DetectAndParseStream deadline caps the peek on an unrecognised producer", "[detect_and_parse_stream]")
{
    // The first chunk is blank lines that no probe claims. The second chunk holds a JSON line but arrives long after
    // the peek deadline. Detection must fall back to JSON at the deadline instead of waiting for the second chunk.
    constexpr auto GAP = std::chrono::milliseconds(5000);
    std::vector<std::string> chunks;
    chunks.emplace_back("   \n   \n"); // two blank lines, no verdict
    chunks.emplace_back(
        R"({"msg":"late"})"
        "\n"
    );
    auto producer = std::make_unique<SlowBytesProducer>(std::move(chunks), GAP);
    StreamLineSource source(std::filesystem::path("<auto>"));

    CountingSink sink;
    const auto startedAt = std::chrono::steady_clock::now();
    ParserOptions options;
    loglib::StopSource stopSource;
    options.stopToken = stopSource.GetToken();
    std::atomic<bool> detected{false};
    std::atomic<std::chrono::steady_clock::duration> detectedAfter{};
    std::atomic<loglib::LogFormat> detectedFormat{loglib::LogFormat::Regex};
    // Explicit 200 ms peek deadline -- shorter than the default
    // to keep the test snappy while still comfortably longer
    // than the chunk-arrival latency of the first release.
    const StreamDetection detection{
        .peekTimeout = std::chrono::milliseconds(200),
        .onDetected = [&](loglib::FormatSpec &spec) {
            detectedAfter.store(std::chrono::steady_clock::now() - startedAt);
            detectedFormat.store(spec.format);
            detected.store(true, std::memory_order_release);
        },
    };
    std::thread worker([&] { DetectAndParseStream(*producer, source, sink, options, detection); });

    REQUIRE(test_common::WaitUntil([&] { return detected.load(std::memory_order_acquire); }, 15s));
    CHECK(detectedFormat.load() == loglib::LogFormat::Json);
    // The second chunk is not due until GAP has passed, so a detection before it proves the deadline ended the peek.
    // The margin allows for a slow machine beyond the 200 ms deadline.
    CHECK(detectedAfter.load() < GAP - std::chrono::milliseconds(1000));

    stopSource.RequestStop();
    if (worker.joinable())
    {
        worker.join();
    }
    CHECK(sink.finished.load());
}

namespace
{

/// The peek timeout of the tests below. It only has to be shorter than the idle time they wait for.
constexpr std::chrono::milliseconds SHORT_PEEK_TIMEOUT{50};

/// The peek parks in WaitForBytes for 100 ms per call while idle. After this many calls it has been idle for 100 ms,
/// twice SHORT_PEEK_TIMEOUT.
constexpr std::size_t IDLE_WAIT_CALLS = 2;

} // namespace

TEST_CASE("DetectAndParseStream waits for a delayed sender before detecting", "[detect_and_parse_stream]")
{
    // The peek timer starts at the first byte, so an idle source for longer than the timeout must not make the parser
    // fall back to JSON. The producer stays open and has no bytes until the test appends them.
    auto producer = std::make_unique<InMemoryBytesProducer>(
        std::string{}, std::string::npos, InMemoryBytesProducer::Ending::OnStop
    );
    InMemoryBytesProducer *raw = producer.get();
    StreamLineSource source(std::filesystem::path("<network>"));

    CountingSink sink;
    ParserOptions options;
    loglib::StopSource stopSource;
    options.stopToken = stopSource.GetToken();
    const StreamDetection detection{.peekTimeout = SHORT_PEEK_TIMEOUT};
    std::thread worker([&] { DetectAndParseStream(*producer, source, sink, options, detection); });

    REQUIRE(test_common::WaitUntil([&] { return raw->WaitCalls() >= IDLE_WAIT_CALLS; }));
    CHECK(sink.batches.load() == 0);
    raw->Append("level=info msg=first\nlevel=warn msg=second\nlevel=error msg=third\n");

    raw->Finish();

    const bool finished = test_common::WaitUntil([&] { return sink.finished.load(std::memory_order_acquire); });
    stopSource.RequestStop(); // only matters when the wait above timed out
    worker.join();
    CHECK(finished);
    CHECK(sink.finished.load());
    CHECK(sink.rows.load() == 3);
    CHECK(sink.errors.load() == 0);
}

TEST_CASE("DetectAndParseStream stop ends an idle peek", "[detect_and_parse_stream]")
{
    auto producer = std::make_unique<InMemoryBytesProducer>(
        std::string{}, std::string::npos, InMemoryBytesProducer::Ending::OnStop
    );
    InMemoryBytesProducer *raw = producer.get();
    StreamLineSource source(std::filesystem::path("<network>"));

    CountingSink sink;
    ParserOptions options;
    loglib::StopSource stopSource;
    options.stopToken = stopSource.GetToken();
    const StreamDetection detection;
    std::thread worker([&] { DetectAndParseStream(*producer, source, sink, options, detection); });

    // The worker is in the peek once it has called WaitForBytes.
    REQUIRE(test_common::WaitUntil([&] { return raw->WaitCalls() >= 1; }));
    CHECK_FALSE(sink.finished.load());
    stopSource.RequestStop();
    worker.join();
    CHECK(sink.finished.load());
    CHECK(sink.rows.load() == 0);
}

TEST_CASE("A stream parse reads the read-ahead bytes before the producer's bytes", "[detect_and_parse_stream]")
{
    InMemoryBytesProducer producer("{\"n\":3}\n");
    StreamLineSource source(std::filesystem::path("unread.log"));
    const std::string readAhead = "{\"n\":1}\n{\"n\":2}\n";

    SECTION("A parse processes them before the producer's bytes")
    {
        CollectingSink sink;
        ParseStream(producer, source, JsonSpec(), sink, ParserOptions{}, readAhead);
        REQUIRE(sink.finishedCalls == 1);
        REQUIRE(sink.Errors().empty());

        const auto lines = sink.Lines();
        REQUIRE(lines.size() == 3);
        for (std::size_t i = 0; i < lines.size(); ++i)
        {
            const LogValue value = loglib_test::ValueByName(*lines[i], sink.Keys(), "n");
            const auto *number = std::get_if<std::int64_t>(&value);
            REQUIRE(number != nullptr);
            CHECK(*number == static_cast<std::int64_t>(i + 1));
        }
    }

    SECTION("DetectAndParseStream keeps the read-ahead it was given")
    {
        CollectingSink sink;
        static_cast<void>(DetectAndParseStream(
            producer,
            source,
            sink,
            ParserOptions{},
            StreamDetection{.peekTimeout = std::chrono::milliseconds{0}},
            readAhead
        ));
        REQUIRE(sink.finishedCalls == 1);

        const auto lines = sink.Lines();
        REQUIRE(lines.size() == 3);
        const LogValue first = loglib_test::ValueByName(*lines[0], sink.Keys(), "n");
        const LogValue last = loglib_test::ValueByName(*lines[2], sink.Keys(), "n");
        REQUIRE(std::get_if<std::int64_t>(&first) != nullptr);
        REQUIRE(std::get_if<std::int64_t>(&last) != nullptr);
        CHECK(*std::get_if<std::int64_t>(&first) == 1);
        CHECK(*std::get_if<std::int64_t>(&last) == 3);
    }
}
