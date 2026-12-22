/**
 * What the parse drivers do when a decoder, a producer or the sink itself throws, or the parse is cancelled: the sink
 * is finished once, it gets what was parsed up to the failure, and the exception goes on to the caller.
 */

#include <loglib_test/format_specs.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/sources.hpp>

#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/parse/internal/line_decoder.hpp>
#include <loglib/parse/internal/static_parser_pipeline.hpp>
#include <loglib/parse/internal/streaming_parse_loop.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;
using namespace loglib::internal;

namespace
{

/** Counts the calls a driver makes, and can throw from OnBatch or OnFinished, which the shared sinks cannot. */
class ThrowingSink final : public ParseSink
{
public:
    enum class ThrowFrom
    {
        Nowhere,
        OnBatch,
        OnFinished,
    };

    explicit ThrowingSink(ThrowFrom throwFrom = ThrowFrom::Nowhere, int throwOnBatchCall = 2)
        : mThrowFrom(throwFrom), mThrowOnBatchCall(throwOnBatchCall)
    {
    }

    KeyIndex &Keys() override
    {
        return mKeys;
    }

    void OnBatch(RowBatch batch) override
    {
        ++batchCalls;
        if (finished > 0 || finishedCalls > 0)
        {
            callAfterFinish = true;
        }
        if (mThrowFrom == ThrowFrom::OnBatch && batchCalls == mThrowOnBatchCall)
        {
            throw BrokenPipe();
        }
        batches.push_back(std::move(batch));
    }

    void OnFinished(bool cancelled) override
    {
        ++finishedCalls;
        wasCancelled = cancelled;
        if (mThrowFrom == ThrowFrom::OnFinished)
        {
            throw BrokenPipe();
        }
        ++finished;
    }

    std::vector<RowBatch> batches;
    int batchCalls = 0;
    int finishedCalls = 0;
    int finished = 0;
    bool wasCancelled = false;
    bool callAfterFinish = false;

    [[nodiscard]] const RowBatch &LastBatch() const
    {
        REQUIRE_FALSE(batches.empty());
        return batches.back();
    }

private:
    ThrowFrom mThrowFrom;
    int mThrowOnBatchCall;
    KeyIndex mKeys;
};

/**
 * A decoder for the static driver. It throws on one line, turns "head" into a record whose "msg" field continues over
 * the indented lines that follow, and skips every other line, so it finds no rows in a file of other lines.
 */
template <class Exception> class ScriptedLineDecoder
{
public:
    ScriptedLineDecoder(std::string throwOnLine, Exception exception)
        : mThrowOnLine(std::move(throwOnLine)), mException(std::move(exception))
    {
    }

    internal::LineDecodeResult Decode(
        std::string_view line, internal::LineContext &ctx, std::vector<CompactLogValue> &out, std::string & /*errorOut*/
    )
    {
        out.clear();
        if (line == mThrowOnLine)
        {
            // The tests throw types that are not derived from std::exception on purpose.
            // NOLINTNEXTLINE(bugprone-std-exception-baseclass,bugprone-exception-copy-constructor-throws,cert-err60-cpp)
            throw mException;
        }
        if (line.starts_with(' '))
        {
            return internal::LineDecodeResult::Continue;
        }
        if (line == "head")
        {
            mTarget = ctx.keys.GetOrInsert("msg");
            const uint64_t offset = ctx.ownedBytes.size();
            ctx.ownedBytes.append(line);
            out.push_back(
                CompactLogValue::MakeOwnedString(offset, static_cast<uint32_t>(line.size())).WithKey(mTarget)
            );
            return internal::LineDecodeResult::Emit;
        }
        return internal::LineDecodeResult::Skip;
    }

    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return mTarget;
    }

private:
    std::string mThrowOnLine;
    Exception mException;
    KeyId mTarget = INVALID_KEY_ID;
};

/** Runs the static driver over about 300 short lines with a decoder that throws on one of them, in the third batch. */
template <class Exception> void RunStaticWithThrowingDecoder(ThrowingSink &sink, Exception exception)
{
    std::string bytes;
    for (int i = 0; i < 300; ++i)
    {
        bytes += "line " + std::to_string(i) + "\n";
    }
    auto source = MemorySource(bytes, "driver_failures_throwing_static.log");
    ParserOptions options;
    options.threads = 2;
    options.batchSizeBytes = 64;
    internal::RunStaticParserPipeline<ScriptedLineDecoder<Exception>>(*source, sink, options, [&] {
        return ScriptedLineDecoder<Exception>("line 30", exception);
    });
}

/** An exception type that is not derived from std::exception. */
struct NonStdException
{
    int code = 0;
};

/** A streaming decoder that throws on the line "boom" and otherwise emits an empty row. */
template <class Exception> class ThrowingLineDecoder
{
public:
    explicit ThrowingLineDecoder(Exception exception)
        : mException(std::move(exception))
    {
    }

    internal::LineDecodeResult Decode(
        std::string_view line,
        internal::LineContext & /*ctx*/,
        std::vector<CompactLogValue> &out,
        std::string & /*errorOut*/
    )
    {
        out.clear();
        if (line == "boom")
        {
            // NOLINTNEXTLINE(bugprone-std-exception-baseclass,bugprone-exception-copy-constructor-throws,cert-err60-cpp)
            throw mException;
        }
        return internal::LineDecodeResult::Emit;
    }

    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return INVALID_KEY_ID;
    }

private:
    Exception mException;
};

template <class Exception> void RunStreamWithThrowingDecoder(ThrowingSink &sink, Exception exception)
{
    InMemoryBytesProducer producer("one\ntwo\nthree\nboom\nfive\nsix\n", 4);
    StreamLineSource source("memory.log");
    ThrowingLineDecoder<Exception> decoder(std::move(exception));
    internal::RunStreamingParseLoop(producer, source, decoder, sink, ParserOptions{});
}

void CheckFinishedWithFailureError(const ThrowingSink &sink, const std::string &what)
{
    CHECK(sink.finished == 1);
    CHECK(sink.finishedCalls == 1);
    CHECK_FALSE(sink.wasCancelled);
    CHECK_FALSE(sink.callAfterFinish);
    const auto &errors = sink.LastBatch().errors;
    REQUIRE(errors.size() >= 1);
    CHECK(errors.back().firstLine == 0);
    CHECK(errors.back().lastLine == 0);
    CHECK(errors.back().message == "Streaming parse failed: " + what);
}

} // namespace

TEST_CASE(
    "A decoder that throws still finishes the sink, once, and the exception goes on", "[driver_failures][failure]"
)
{
    SECTION("the static driver")
    {
        ThrowingSink sink;
        CHECK_THROWS_WITH(RunStaticWithThrowingDecoder(sink, std::runtime_error("decoder failed")), "decoder failed");
        CheckFinishedWithFailureError(sink, "decoder failed");
    }
    SECTION("the streaming driver")
    {
        ThrowingSink sink;
        CHECK_THROWS_WITH(RunStreamWithThrowingDecoder(sink, std::runtime_error("decoder failed")), "decoder failed");
        CheckFinishedWithFailureError(sink, "decoder failed");
        // The rows committed before the failing line were delivered, and the lines read so far are counted.
        std::size_t rows = 0;
        for (const RowBatch &batch : sink.batches)
        {
            rows += batch.lines.size();
        }
        // The record that was still open when the decoder threw is delivered as well.
        CHECK(rows == 3);
        CHECK(sink.LastBatch().lastLineNumber == 4);
    }
    SECTION("an exception that is not a std::exception")
    {
        ThrowingSink sink;
        CHECK_THROWS(RunStreamWithThrowingDecoder(sink, NonStdException{42}));
        CheckFinishedWithFailureError(sink, "unknown exception");
    }
}

namespace
{

/** A streaming decoder for multi-line records: "head" starts a record, "  more" continues it and "boom" throws. */
class OpenRecordDecoder
{
public:
    internal::LineDecodeResult Decode(
        std::string_view line, internal::LineContext &ctx, std::vector<CompactLogValue> &out, std::string & /*errorOut*/
    )
    {
        out.clear();
        if (line == "boom")
        {
            throw std::runtime_error("producer failed");
        }
        if (line.starts_with(' '))
        {
            return internal::LineDecodeResult::Continue;
        }
        mTarget = ctx.keys.GetOrInsert("msg");
        ctx.ownedBytes.append(line);
        out.push_back(CompactLogValue::MakeOwnedString(0, static_cast<uint32_t>(line.size())).WithKey(mTarget));
        return internal::LineDecodeResult::Emit;
    }

    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return mTarget;
    }

private:
    KeyId mTarget = INVALID_KEY_ID;
};

[[nodiscard]] std::size_t CountRows(const ThrowingSink &sink)
{
    std::size_t rows = 0;
    for (const RowBatch &batch : sink.batches)
    {
        rows += batch.lines.size();
    }
    return rows;
}

} // namespace

TEST_CASE("A failed parse still delivers the record that was open", "[driver_failures][failure]")
{
    SECTION("the static driver")
    {
        // The first batch holds the record "head" and ends in its continuation lines. The second batch throws, so the
        // record is still held when the parse fails.
        std::string bytes = "head\n";
        for (int i = 0; i < 12; ++i)
        {
            bytes += "  more continuation text\n";
        }
        bytes += "boom\n";
        auto source = MemorySource(bytes, "driver_failures_open_record_static.log");
        // With one thread, TBB takes the first batch through every stage before it reads the second, so the record is
        // held when the second batch throws.
        ParserOptions options;
        options.threads = 1;
        options.batchSizeBytes = 64;
        ThrowingSink sink;
        CHECK_THROWS_WITH(
            (internal::RunStaticParserPipeline<ScriptedLineDecoder<std::runtime_error>>(
                *source,
                sink,
                options,
                [] { return ScriptedLineDecoder<std::runtime_error>("boom", std::runtime_error("producer failed")); }
            )),
            "producer failed"
        );
        CheckFinishedWithFailureError(sink, "producer failed");
        CHECK(CountRows(sink) == 1);
    }
    SECTION("the streaming driver")
    {
        InMemoryBytesProducer producer("head\n  more\nboom\nlater\n", 4);
        StreamLineSource source("memory.log");
        OpenRecordDecoder decoder;
        ThrowingSink sink;
        CHECK_THROWS_WITH(
            internal::RunStreamingParseLoop(producer, source, decoder, sink, ParserOptions{}), "producer failed"
        );
        CheckFinishedWithFailureError(sink, "producer failed");
        CHECK(CountRows(sink) == 1);
    }
}

TEST_CASE("A cancelled operation finishes the sink as cancelled and goes on", "[driver_failures][failure]")
{
    SECTION("the static driver")
    {
        ThrowingSink sink;
        CHECK_THROWS_AS(RunStaticWithThrowingDecoder(sink, OperationCancelled("stop")), OperationCancelled);
        CHECK(sink.finished == 1);
        CHECK(sink.wasCancelled);
        CHECK_FALSE(sink.callAfterFinish);
    }
    SECTION("the streaming driver")
    {
        ThrowingSink sink;
        CHECK_THROWS_AS(RunStreamWithThrowingDecoder(sink, OperationCancelled("stop")), OperationCancelled);
        CHECK(sink.finished == 1);
        CHECK(sink.wasCancelled);
        CHECK_FALSE(sink.callAfterFinish);
    }
}

TEST_CASE("A sink that threw is not called again", "[driver_failures][failure]")
{
    SECTION("from OnBatch, in the streaming driver")
    {
        ThrowingSink sink(ThrowingSink::ThrowFrom::OnBatch);
        std::string bytes;
        for (int i = 0; i < 2000; ++i)
        {
            bytes += "line " + std::to_string(i) + "\n";
        }
        InMemoryBytesProducer producer(bytes, 4096);
        StreamLineSource source("memory.log");
        ThrowingLineDecoder<std::runtime_error> decoder(std::runtime_error("unused"));
        // 250 rows make a batch, so the second batch throws on the sink's second call.
        CHECK_THROWS_AS(internal::RunStreamingParseLoop(producer, source, decoder, sink, ParserOptions{}), BrokenPipe);
        CHECK(sink.batchCalls == 2);
        CHECK(sink.finishedCalls == 0);
    }
    SECTION("from OnBatch, in the static driver")
    {
        // The decoder finds no rows here, so the only batch is the last one, sent when the pipeline finishes.
        ThrowingSink sink(ThrowingSink::ThrowFrom::OnBatch, 1);
        std::string bytes;
        for (int i = 0; i < 2000; ++i)
        {
            bytes += "line " + std::to_string(i) + "\n";
        }
        auto source = MemorySource(bytes, "driver_failures_sink_throws.log");
        ParserOptions options;
        options.batchSizeBytes = 64;
        CHECK_THROWS_AS(
            (internal::RunStaticParserPipeline<ScriptedLineDecoder<std::runtime_error>>(
                *source,
                sink,
                options,
                [] { return ScriptedLineDecoder<std::runtime_error>("unused", std::runtime_error("unused")); }
            )),
            BrokenPipe
        );
        CHECK(sink.batchCalls == 1);
        CHECK(sink.finishedCalls == 0);
    }
    SECTION("from OnFinished")
    {
        ThrowingSink sink(ThrowingSink::ThrowFrom::OnFinished);
        InMemoryBytesProducer producer("one\ntwo\n", 4);
        StreamLineSource source("memory.log");
        ThrowingLineDecoder<std::runtime_error> decoder(std::runtime_error("unused"));
        CHECK_THROWS_AS(internal::RunStreamingParseLoop(producer, source, decoder, sink, ParserOptions{}), BrokenPipe);
        CHECK(sink.finishedCalls == 1);
        CHECK(sink.batchCalls >= 1);
    }
}

namespace
{

/**
 * Serves bytes up to an offset and then throws from Read while more bytes are left, as a producer does when its
 * connection or device fails in the middle of a stream.
 */
class ThrowingProducer final : public BytesProducer
{
public:
    ThrowingProducer(std::string bytes, std::size_t failAt, std::size_t chunkSize)
        : mBytes(std::move(bytes)), mFailAt(failAt), mChunkSize(chunkSize)
    {
    }

    std::size_t Read(std::span<char> buffer) override
    {
        if (mCursor >= mFailAt)
        {
            throw std::runtime_error("producer failed");
        }
        const std::size_t give = std::min({mFailAt - mCursor, buffer.size(), mChunkSize});
        std::copy_n(mBytes.data() + mCursor, give, buffer.data());
        mCursor += give;
        return give;
    }

    void WaitForBytes(std::chrono::milliseconds /*timeout*/) override
    {
    }

    void Stop() noexcept override
    {
    }

    [[nodiscard]] bool IsClosed() const noexcept override
    {
        return false;
    }

    [[nodiscard]] std::string DisplayName() const override
    {
        return "throwing";
    }

private:
    std::string mBytes;
    std::size_t mFailAt;
    std::size_t mChunkSize;
    std::size_t mCursor = 0;
};

} // namespace

TEST_CASE("A producer that throws while streaming still finishes the sink once", "[driver_failures][failure][producer]")
{
    // The producer fails after 20 of 40 lines, with the rest of the stream still unread.
    std::string bytes;
    std::size_t failAt = 0;
    for (int i = 0; i < 40; ++i)
    {
        bytes += R"({"id":)" + std::to_string(i) + "}\n";
        if (i == 19)
        {
            failAt = bytes.size();
        }
    }

    for (const std::size_t chunk : {std::size_t{1}, std::size_t{7}, std::size_t{4096}})
    {
        CAPTURE(chunk);
        ThrowingProducer producer(bytes, failAt, chunk);
        StreamLineSource source("memory.log");
        CollectingSink sink;

        CHECK_THROWS_MATCHES(
            ParseStream(producer, source, JsonSpec(), sink, ParserOptions{}),
            std::runtime_error,
            Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("producer failed"))
        );
        CHECK(sink.finishedCalls == 1);
        // Every complete line read before the failure reached the sink, and nothing after it.
        CHECK(sink.RowCount() == 20);
        // The failure is reported to the sink as an error, and then it goes on to the caller.
        const std::vector<ParseError> errors = sink.Errors();
        REQUIRE(errors.size() == 1);
        CHECK(errors.front().message.contains("producer failed"));
    }
}
