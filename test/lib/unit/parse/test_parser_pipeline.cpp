#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/internal/record_assembler.hpp>
#include <loglib/parse/internal/static_parser_pipeline.hpp>
#include <loglib/parse/internal/streaming_parse_loop.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/time/internal/timestamp_promotion.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/info.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/**
 * A small decoder that tests the shared drivers without a real format. Each line is one record of space-separated
 * key=value fields. A line that starts with an exclamation mark is a parse error, which covers per-line errors without
 * a syntax-error fixture. With multiline set, an indented line continues the last field of the previous record. With
 * targetless set, indented lines are continuation lines but the format names no field for them. A line that starts with
 * "throw" makes the decoder throw.
 */
class KeyValueLineDecoder
{
public:
    explicit KeyValueLineDecoder(bool multiline, bool targetless = false)
        : mMultiline(multiline), mTargetless(targetless)
    {
    }

    loglib::internal::LineDecodeResult Decode(
        std::string_view line, loglib::internal::LineContext &ctx, std::vector<CompactLogValue> &out, std::string &error
    )
    {
        out.clear();
        if (line.starts_with("throw"))
        {
            throw std::runtime_error("decoder failure");
        }
        if (mMultiline && (line.front() == ' ' || line.front() == '\t'))
        {
            return loglib::internal::LineDecodeResult::Continue;
        }
        if (line.front() == '!')
        {
            error = "injected parser failure";
            return loglib::internal::LineDecodeResult::Error;
        }

        KeyId lastSourceOrderKey = INVALID_KEY_ID;
        size_t pos = 0;
        while (pos < line.size())
        {
            while (pos < line.size() && line[pos] == ' ')
            {
                ++pos;
            }
            if (pos >= line.size())
            {
                break;
            }
            const size_t fieldStart = pos;
            while (pos < line.size() && line[pos] != ' ')
            {
                ++pos;
            }
            const std::string_view field = line.substr(fieldStart, pos - fieldStart);
            const size_t eq = field.find('=');
            if (eq == std::string_view::npos)
            {
                continue;
            }
            const std::string_view keyView = field.substr(0, eq);
            const std::string_view valueView = field.substr(eq + 1);

            const KeyId keyId = loglib::internal::InternKeyVia(keyView, ctx.keys, ctx.keyCache);

            // The bytes of the value are kept in the owned buffer, and the value refers to them.
            const uint64_t offset = ctx.ownedBytes.size();
            ctx.ownedBytes.append(valueView.data(), valueView.size());
            const auto val = CompactLogValue::MakeOwnedString(offset, static_cast<uint32_t>(valueView.size()));
            auto it = out.begin();
            while (it != out.end() && it->Key() < keyId)
            {
                ++it;
            }
            if (it != out.end() && it->Key() == keyId)
            {
                *it = val.WithKey(keyId);
            }
            else
            {
                out.insert(it, val.WithKey(keyId));
            }
            lastSourceOrderKey = keyId;
        }

        if (out.empty())
        {
            error = "no key=value pairs";
            return loglib::internal::LineDecodeResult::Error;
        }
        mContinuationTarget = lastSourceOrderKey;
        return loglib::internal::LineDecodeResult::Emit;
    }

    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return mMultiline && !mTargetless ? mContinuationTarget : INVALID_KEY_ID;
    }

private:
    bool mMultiline;
    bool mTargetless;
    KeyId mContinuationTarget = INVALID_KEY_ID;
};

/** How the key-value test parser treats lines that continue a record. */
struct KeyValueParseMode
{
    /** A continuation line is joined to the last value of the record it follows. */
    bool multiline = false;

    /** The decoder names no value for a continuation line to join. */
    bool targetless = false;
};

/** Runs the static pipeline over a file of space-separated key=value lines. */
void ParseKeyValueLines(
    FileLineSource &source, ParseSink &sink, const ParserOptions &options, KeyValueParseMode mode = {}
)
{
    loglib::internal::RunStaticParserPipeline<KeyValueLineDecoder>(source, sink, options, [mode] {
        return KeyValueLineDecoder(mode.multiline, mode.targetless);
    });
}

/** Writes the given lines to a file in a scratch directory of its own, so FileLineSource can map it. */
class TextFixture
{
public:
    explicit TextFixture(std::string_view content, const std::string &name = "test_kv.log")
        : mPath(mDirectory.Write(name, content))
    {
    }

    [[nodiscard]] const std::filesystem::path &Path() const noexcept
    {
        return mPath;
    }

private:
    test_common::TempDir mDirectory{"pipeline"};
    std::filesystem::path mPath;
};

std::string GenerateRecords(size_t count)
{
    std::string content;
    content.reserve(count * 64);
    for (size_t i = 0; i < count; ++i)
    {
        content += "level=info index=" + std::to_string(i) + " msg=hello\n";
    }
    return content;
}

} // namespace

/**
 * The end of a batch is computed from what is left, so that no pointer goes past the end of a file that is smaller than
 * a batch. The smallest such file is one short line.
 */
TEST_CASE("A file smaller than a batch is parsed without passing its end", "[parser_pipeline]")
{
    const TextFixture fixture("level=info msg=tiny\n", "test_kv_tiny.log");
    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 4 * 1024 * 1024; // larger than the file

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options);

    REQUIRE(sink.finishedCalls == 1);
    REQUIRE_FALSE(sink.cancelled);
    REQUIRE(sink.batches.size() == 1);
    REQUIRE(sink.batches.front().lines.size() == 1);
}

TEST_CASE("A thread count above the limit counts as the limit", "[parser_pipeline]")
{
    ParserOptions options;
    options.threads = MAX_PARSE_THREADS;
    CHECK(loglib::internal::ResolvePipelineSettings(options, 0).effectiveThreads == MAX_PARSE_THREADS);
    // The thread pool aborts the process at counts this high.
    options.threads = 100000;
    CHECK(loglib::internal::ResolvePipelineSettings(options, 0).effectiveThreads == MAX_PARSE_THREADS);
}

TEST_CASE("Only the parts of the default batches follow the file size", "[parser_pipeline]")
{
    constexpr size_t KIB = 1024;
    constexpr size_t MIB = 1024 * KIB;
    ParserOptions options;
    options.threads = 8;
    const auto settingsFor = [&options](size_t fileBytes) {
        return loglib::internal::ResolvePipelineSettings(options, fileBytes);
    };

    CHECK(settingsFor(0).partBytes == 128 * KIB);
    CHECK(settingsFor(1 * MIB).partBytes == 128 * KIB);
    CHECK(settingsFor(16 * MIB).partBytes == 512 * KIB);
    CHECK(settingsFor(1024 * MIB).partBytes == DEFAULT_PARSE_BATCH_BYTES);
    CHECK(settingsFor(1 * MIB).batchBytes == DEFAULT_PARSE_BATCH_BYTES);
    CHECK(settingsFor(1024 * MIB).batchBytes == DEFAULT_PARSE_BATCH_BYTES);

    options.threads = 16;
    CHECK(settingsFor(16 * MIB).partBytes == 256 * KIB);

    options.batchSizeBytes = 100;
    CHECK(settingsFor(1024 * MIB).batchBytes == 100);
    CHECK(settingsFor(1024 * MIB).partBytes == 100);
}

/**
 * The table detects column types batch by batch, so batches that follow the thread count would let the types follow it
 * too. An explicit batch size is never cut into parts, which makes it the reference. Every batch has more lines than
 * the flush limit, so the flush timer plays no role.
 */
TEST_CASE("The sink gets the same batches when they are decoded in parts", "[parser_pipeline]")
{
    const TextFixture fixture(GenerateRecords(120'000));
    const auto linesOfBatches = [&fixture](const ParserOptions &options) {
        CollectingSink sink;
        FileLineSource source(fixture.Path());
        ParseKeyValueLines(source, sink, options);
        std::vector<std::pair<size_t, size_t>> lines;
        lines.reserve(sink.batches.size());
        for (const RowBatch &batch : sink.batches)
        {
            lines.emplace_back(batch.firstLineNumber, batch.lines.size());
        }
        return lines;
    };

    ParserOptions whole;
    whole.batchSizeBytes = DEFAULT_PARSE_BATCH_BYTES;
    const auto expected = linesOfBatches(whole);
    REQUIRE(expected.size() > 3);

    for (const unsigned int threads : {1U, 4U, 16U})
    {
        INFO("threads " << threads);
        ParserOptions options;
        options.threads = threads;
        CHECK(linesOfBatches(options) == expected);
    }
}

/**
 * A sink gets at least one batch, which may be empty, before it is finished, also for an empty file and for a parse
 * that is stopped before it starts.
 */
TEST_CASE("Empty and early stopped parses still deliver one batch", "[parser_pipeline]")
{
    SECTION("Empty file")
    {
        const TextFixture fixture(std::string{}, "test_kv_empty.log");
        ParserOptions options;
        options.threads = 1;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        ParseKeyValueLines(source, sink, options);

        CHECK(sink.finishedCalls == 1);
        CHECK_FALSE(sink.cancelled);
        REQUIRE(sink.batches.size() == 1);
        CHECK(sink.batches.front().lines.empty());
        CHECK(sink.batches.front().firstLineNumber == 1);
    }

    SECTION("Stop requested before parse starts")
    {
        const TextFixture fixture("level=info msg=hi\n", "test_kv_stop_before.log");
        StopSource stopSource;
        stopSource.RequestStop();
        ParserOptions options;
        options.stopToken = stopSource.GetToken();
        options.threads = 1;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        ParseKeyValueLines(source, sink, options);

        CHECK(sink.finishedCalls == 1);
        CHECK(sink.cancelled);
        REQUIRE(sink.batches.size() == 1);
        CHECK(sink.batches.front().lines.empty());
        CHECK(sink.batches.front().firstLineNumber == 1);
    }
}

/** The first line number is taken from the first batch that has lines, so it never lies past the first line. */
TEST_CASE("The first line number of a batch matches its first line", "[parser_pipeline]")
{
    // Six errors and then six records. The batch size ends the first batch after the errors.
    std::string content;
    for (int i = 0; i < 6; ++i)
    {
        content += "!err" + std::to_string(i) + "\n";
    }
    const size_t errorBlockBytes = content.size();
    for (int i = 0; i < 6; ++i)
    {
        content += "level=info index=" + std::to_string(i) + "\n";
    }

    const TextFixture fixture(content, "test_kv_empty_primed.log");
    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = errorBlockBytes - 1;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options);

    REQUIRE_FALSE(sink.cancelled);
    REQUIRE_FALSE(sink.batches.empty());
    for (const auto &b : sink.batches)
    {
        if (!b.lines.empty())
        {
            const size_t firstObservedLine = b.lines.front().LineId();
            CAPTURE(b.firstLineNumber, firstObservedLine);
            // The errors are a chunk of their own, so the first line number comes from the chunk of records. Line
            // numbers in errors count from 1.
            CHECK(b.firstLineNumber == firstObservedLine + 1);
        }
    }
}

TEST_CASE("A parse of several batches delivers lines and new keys", "[parser_pipeline]")
{
    constexpr size_t RECORD_COUNT = 5'000;
    const TextFixture fixture(GenerateRecords(RECORD_COUNT));
    ParserOptions options;
    options.batchSizeBytes = 8 * 1024;
    options.threads = 2;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options);

    REQUIRE(sink.finishedCalls == 1);
    REQUIRE_FALSE(sink.cancelled);
    REQUIRE_FALSE(sink.batches.empty());

    size_t totalLines = 0;
    std::vector<std::string> allNewKeys;
    for (const auto &b : sink.batches)
    {
        totalLines += b.lines.size();
        for (const auto &k : b.newKeys)
        {
            allNewKeys.push_back(k);
        }
    }
    REQUIRE(totalLines == RECORD_COUNT);

    std::ranges::sort(allNewKeys);
    REQUIRE(allNewKeys == std::vector<std::string>{"index", "level", "msg"});

    LogValue lastIndex = ValueByName(sink.batches.back().lines.back(), sink.Keys(), "index");
    REQUIRE(std::holds_alternative<std::string>(lastIndex));
    REQUIRE(std::get<std::string>(lastIndex) == std::to_string(RECORD_COUNT - 1));
}

TEST_CASE("Errors of single lines reach the batches", "[parser_pipeline]")
{
    std::string content = "level=info msg=ok\n";
    content += "!boom\n";
    content += "level=warn msg=ok2\n";
    content += "!second_error\n";

    const TextFixture fixture(content);
    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 1024 * 1024;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options);

    REQUIRE_FALSE(sink.cancelled);

    size_t totalLines = 0;
    std::vector<std::string> allErrors;
    for (const auto &b : sink.batches)
    {
        totalLines += b.lines.size();
        for (const auto &e : b.errors)
        {
            allErrors.push_back(FormatParseError(e));
        }
    }
    REQUIRE(totalLines == 2);
    REQUIRE(allErrors.size() == 2);
    REQUIRE(allErrors[0].contains("Error on line 2"));
    REQUIRE(allErrors[1].contains("Error on line 4"));
}

/**
 * A decoder counts lines from the start of its batch, so the number has to be turned into that of the file before the
 * error reaches the sink.
 */
TEST_CASE("Error line numbers count from the start of the file across batches", "[parser_pipeline]")
{
    // Every hundredth line is malformed and the batches are tiny, so the errors come from several batches.
    std::string content;
    constexpr size_t TOTAL_LINES = 600;
    constexpr size_t ERROR_EVERY = 100;
    std::vector<size_t> expectedErrorLines;
    for (size_t i = 1; i <= TOTAL_LINES; ++i)
    {
        if (i % ERROR_EVERY == 0)
        {
            content += "!boom_" + std::to_string(i) + "\n";
            expectedErrorLines.push_back(i);
        }
        else
        {
            content += "index=" + std::to_string(i) + "\n";
        }
    }

    const TextFixture fixture(content, "test_kv_multi_batch_errors.log");
    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 4 * 1024;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options);

    REQUIRE_FALSE(sink.cancelled);
    REQUIRE_FALSE(sink.batches.empty());

    std::vector<std::string> allErrors;
    for (const auto &b : sink.batches)
    {
        for (const auto &e : b.errors)
        {
            allErrors.push_back(FormatParseError(e));
        }
    }
    REQUIRE(allErrors.size() == expectedErrorLines.size());
    for (size_t i = 0; i < expectedErrorLines.size(); ++i)
    {
        const std::string expected = "Error on line " + std::to_string(expectedErrorLines[i]);
        INFO("error #" << i << " text: " << allErrors[i] << ", expected to start with: " << expected);
        CHECK(allErrors[i].contains(expected));
    }
}

TEST_CASE("Cancellation takes at most the batches already in flight", "[parser_pipeline]")
{
    constexpr size_t RECORD_COUNT = 200'000;
    const TextFixture fixture(GenerateRecords(RECORD_COUNT));
    constexpr size_t BATCH_BYTES = 64 * 1024;
    constexpr unsigned int THREADS = 4;

    ParserOptions options;
    options.batchSizeBytes = BATCH_BYTES;
    options.threads = THREADS;

    struct CancellingSink : CollectingSink
    {
        StopSource stop;
        std::chrono::steady_clock::time_point requestedAt;
        std::chrono::steady_clock::time_point finishedAt;
        size_t batchCount = 0;

        void OnBatch(RowBatch batch) override
        {
            CollectingSink::OnBatch(std::move(batch));
            ++batchCount;
            if (batchCount == 1 && !stop.StopRequested())
            {
                requestedAt = std::chrono::steady_clock::now();
                stop.RequestStop();
            }
        }
        void OnFinished(bool wasCancelled) override
        {
            finishedAt = std::chrono::steady_clock::now();
            CollectingSink::OnFinished(wasCancelled);
        }
    };

    CancellingSink sink;
    options.stopToken = sink.stop.GetToken();

    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options);

    REQUIRE(sink.cancelled);
    const auto latency = sink.finishedAt - sink.requestedAt;
    const auto latencyMs = std::chrono::duration<double, std::milli>(latency).count();

    // The pipeline keeps twice as many batches in flight as it has threads, which bounds the work left when a parse is
    // cancelled.
    INFO(
        "Cancellation latency = " << latencyMs << " ms (threads=" << THREADS << ", batch=" << BATCH_BYTES << " bytes)"
    );

    REQUIRE(latency >= std::chrono::nanoseconds{0});
    REQUIRE(latencyMs < 2000.0);
}

TEST_CASE("Timestamps are converted by the shared step after decoding", "[parser_pipeline]")
{
    InitializeTimezoneData();

    std::string content;
    content += "ts=2024-01-15T10:00:00Z level=info msg=first\n";
    content += "ts=2024-01-15T10:00:01Z level=info msg=second\n";
    content += "ts=2024-01-15T10:00:02Z level=warn msg=third\n";
    const TextFixture fixture(content);
    auto configuration = std::make_shared<LogConfiguration>();
    Column timeColumn;
    timeColumn.header = "Timestamp";
    timeColumn.keys = {"ts"};
    timeColumn.type = ColumnType::Time;
    timeColumn.parseFormats = {"%FT%TZ"};
    configuration->columns.push_back(timeColumn);

    ParserOptions options;
    options.columns = configuration->columns;
    options.threads = 1;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options);

    size_t promoted = 0;
    size_t totalLines = 0;
    for (const auto &b : sink.batches)
    {
        for (const auto &line : b.lines)
        {
            ++totalLines;
            const LogValue v = ValueByName(line, sink.Keys(), "ts");
            if (std::holds_alternative<TimeStamp>(v))
            {
                ++promoted;
            }
        }
    }
    REQUIRE(totalLines == 3);
    REQUIRE(promoted == 3);
}

TEST_CASE("A continuation line in the next batch joins the open record in the pipeline", "[parser_pipeline]")
{
    std::string content;
    content += "level=info msg=first\n";
    content += "\tframe A1\n";
    content += "\tframe A2\n";
    content += "level=warn msg=second\n";
    content += "\tframe B1\n";
    content += "\tframe B2\n";

    const TextFixture fixture(content, "test_kv_multiline_xbatch.log");

    const size_t firstThreeLineBytes = std::string_view("level=info msg=first\n\tframe A1\n\tframe A2\n").size();

    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = firstThreeLineBytes;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options, {.multiline = true});

    REQUIRE_FALSE(sink.cancelled);
    REQUIRE_FALSE(sink.batches.empty());

    std::vector<const LogLine *> allLines;
    for (const auto &b : sink.batches)
    {
        for (const auto &line : b.lines)
        {
            allLines.push_back(&line);
        }
    }
    REQUIRE(allLines.size() == 2);

    LogValue msgA = ValueByName(*allLines[0], sink.Keys(), "msg");
    REQUIRE(std::holds_alternative<std::string>(msgA));
    const std::string &msgAStr = std::get<std::string>(msgA);
    INFO("record A msg: " << msgAStr);
    CHECK(msgAStr.contains("first"));
    CHECK(msgAStr.contains("frame A1"));
    CHECK(msgAStr.contains("frame A2"));

    LogValue msgB = ValueByName(*allLines[1], sink.Keys(), "msg");
    REQUIRE(std::holds_alternative<std::string>(msgB));
    const std::string &msgBStr = std::get<std::string>(msgB);
    INFO("record B msg: " << msgBStr);
    CHECK(msgBStr.contains("second"));
    CHECK(msgBStr.contains("frame B1"));
    CHECK(msgBStr.contains("frame B2"));

    std::vector<uint64_t> allOffsets;
    for (const auto &b : sink.batches)
    {
        allOffsets.insert(allOffsets.end(), b.localLineOffsets.begin(), b.localLineOffsets.end());
    }
    REQUIRE(allOffsets.size() == 6);
}

TEST_CASE("Leading continuation lines keep an offset for each physical line", "[parser_pipeline]")
{
    std::string content;
    content += "level=error msg=first\n";
    content += "\tframe A1\n";
    content += "\tframe A2\n";
    content += "\tframe A3\n";
    content += "level=info msg=second\n";

    const TextFixture fixture(content, "test_kv_multiline_leading_cont.log");

    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = std::string_view("level=error msg=first\n").size();

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options, {.multiline = true});

    REQUIRE_FALSE(sink.cancelled);

    std::vector<const LogLine *> allLines;
    for (const auto &b : sink.batches)
    {
        for (const auto &line : b.lines)
        {
            allLines.push_back(&line);
        }
    }
    REQUIRE(allLines.size() == 2);

    LogValue msgA = ValueByName(*allLines[0], sink.Keys(), "msg");
    REQUIRE(std::holds_alternative<std::string>(msgA));
    const std::string &msgAStr = std::get<std::string>(msgA);
    CHECK(msgAStr.contains("first"));
    CHECK(msgAStr.contains("frame A1"));
    CHECK(msgAStr.contains("frame A2"));
    CHECK(msgAStr.contains("frame A3"));

    std::vector<uint64_t> allOffsets;
    for (const auto &b : sink.batches)
    {
        allOffsets.insert(allOffsets.end(), b.localLineOffsets.begin(), b.localLineOffsets.end());
    }
    REQUIRE(allOffsets.size() == 5);
    for (size_t i = 1; i < allOffsets.size(); ++i)
    {
        CHECK(allOffsets[i] > allOffsets[i - 1]);
    }
}

TEST_CASE("A continuation line at the start of a file is an error", "[parser_pipeline]")
{
    std::string content;
    content += "\torphan frame at column 0\n";
    content += "level=info msg=real\n";

    const TextFixture fixture(content, "test_kv_orphan_continuation.log");

    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 1024 * 1024;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options, {.multiline = true});

    REQUIRE_FALSE(sink.cancelled);

    size_t totalLines = 0;
    std::vector<std::string> allErrors;
    for (const auto &b : sink.batches)
    {
        totalLines += b.lines.size();
        for (const auto &e : b.errors)
        {
            allErrors.push_back(FormatParseError(e));
        }
    }
    CHECK(totalLines == 1);
    REQUIRE_FALSE(allErrors.empty());
    INFO("first error: " << allErrors.front());
    CHECK(allErrors.front().contains("1 orphaned continuation line dropped."));
}

TEST_CASE("A multiline record at the end of a file is delivered", "[parser_pipeline]")
{
    std::string content;
    content += "level=info msg=only\n";
    content += "\tfollowup 1\n";
    content += "\tfollowup 2\n";

    const TextFixture fixture(content, "test_kv_multiline_eof.log");

    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 1024 * 1024;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options, {.multiline = true});

    REQUIRE_FALSE(sink.cancelled);

    std::vector<const LogLine *> allLines;
    for (const auto &b : sink.batches)
    {
        for (const auto &line : b.lines)
        {
            allLines.push_back(&line);
        }
    }
    REQUIRE(allLines.size() == 1);

    LogValue msg = ValueByName(*allLines[0], sink.Keys(), "msg");
    REQUIRE(std::holds_alternative<std::string>(msg));
    const std::string &msgStr = std::get<std::string>(msg);
    INFO("record msg: " << msgStr);
    CHECK(msgStr.contains("only"));
    CHECK(msgStr.contains("followup 1"));
    CHECK(msgStr.contains("followup 2"));
}

namespace
{

/** A sink that reads the TBB limits inside and outside the parse while the parse delivers its first batch. */
class ConcurrencyProbeSink : public CollectingSink
{
public:
    void OnBatch(RowBatch batch) override
    {
        if (!probed)
        {
            probed = true;
            insideConcurrency = oneapi::tbb::this_task_arena::max_concurrency();
            // A thread that is not part of the parse keeps the process limits.
            std::thread other([this] {
                outsideConcurrency = oneapi::tbb::this_task_arena::max_concurrency();
                outsideParallelism =
                    oneapi::tbb::global_control::active_value(oneapi::tbb::global_control::max_allowed_parallelism);
            });
            other.join();
        }
        CollectingSink::OnBatch(std::move(batch));
    }

    bool probed = false;
    int insideConcurrency = 0;
    int outsideConcurrency = 0;
    size_t outsideParallelism = 0;
};

} // namespace

TEST_CASE("Static pipeline limits its own threads and not the process", "[parser_pipeline]")
{
    const TextFixture fixture(GenerateRecords(1000), "test_kv_arena.log");
    ParserOptions options;
    options.threads = 1;
    const size_t parallelismBefore =
        oneapi::tbb::global_control::active_value(oneapi::tbb::global_control::max_allowed_parallelism);

    ConcurrencyProbeSink sink;
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options);

    REQUIRE(sink.probed);
    CHECK(sink.insideConcurrency == 1);
    CHECK(sink.outsideConcurrency == oneapi::tbb::info::default_concurrency());
    // The parse sets no process-wide limit, so other TBB users keep the parallelism they had before it.
    CHECK(sink.outsideParallelism == parallelismBefore);
}

namespace
{

/** The text of the msg field of every row the sink got, in order. */
std::vector<std::string> MessagesOf(CollectingSink &sink)
{
    std::vector<std::string> messages;
    for (const RowBatch &batch : sink.batches)
    {
        for (const LogLine &line : batch.lines)
        {
            const LogValue value = ValueByName(line, sink.Keys(), "msg");
            messages.push_back(std::holds_alternative<std::string>(value) ? std::get<std::string>(value) : "");
        }
    }
    return messages;
}

std::vector<ParseError> ErrorsOf(const CollectingSink &sink)
{
    std::vector<ParseError> errors;
    for (const RowBatch &batch : sink.batches)
    {
        errors.insert(errors.end(), batch.errors.begin(), batch.errors.end());
    }
    return errors;
}

std::vector<MultiLineRecordSpan> SpansOf(const CollectingSink &sink)
{
    std::vector<MultiLineRecordSpan> spans;
    for (const RowBatch &batch : sink.batches)
    {
        spans.insert(spans.end(), batch.multiLineSpans.begin(), batch.multiLineSpans.end());
    }
    return spans;
}

} // namespace

TEST_CASE("A record carried over many batches of one line keeps every line", "[parser_pipeline]")
{
    std::string content = "level=info msg=first\n";
    std::string expected = "first";
    for (int i = 0; i < 40; ++i)
    {
        content += "\tframe " + std::to_string(i) + "\n";
        expected += "\n\tframe " + std::to_string(i);
    }
    content += "level=warn msg=second\n";
    const TextFixture fixture(content, "test_kv_carry_many.log");

    for (const unsigned threads : {1U, 4U})
    {
        ParserOptions options;
        options.threads = threads;
        options.batchSizeBytes = 1;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        ParseKeyValueLines(source, sink, options, {.multiline = true});

        REQUIRE_FALSE(sink.cancelled);
        const std::vector<std::string> messages = MessagesOf(sink);
        REQUIRE(messages.size() == 2);
        CHECK(messages[0] == expected);
        CHECK(messages[1] == "second");
        CHECK(ErrorsOf(sink).empty());
        const auto spans = SpansOf(sink);
        REQUIRE(spans.size() == 1);
        CHECK(spans[0].headerLineId == 0);
        CHECK(spans[0].lastLineId == 40);
    }
}

TEST_CASE("A time key found by its name is converted on a carried record", "[parser_pipeline]")
{
    InitializeTimezoneData();
    const std::string content = "ts=2024-01-15T10:00:00Z level=info msg=first\n\tframe A\n\tframe B\n"
                                "ts=2024-01-15T10:00:01Z level=info msg=second\n\tframe C\n";
    const TextFixture fixture(content, "test_kv_carry_time.log");

    for (const unsigned threads : {1U, 4U})
    {
        ParserOptions options;
        options.threads = threads;
        options.batchSizeBytes = 1;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        ParseKeyValueLines(source, sink, options, {.multiline = true});

        size_t rows = 0;
        for (const RowBatch &batch : sink.batches)
        {
            for (const LogLine &line : batch.lines)
            {
                ++rows;
                CHECK(std::holds_alternative<TimeStamp>(ValueByName(line, sink.Keys(), "ts")));
            }
        }
        CHECK(rows == 2);
        const std::vector<std::string> messages = MessagesOf(sink);
        REQUIRE(messages.size() == 2);
        CHECK(messages[0] == "first\n\tframe A\n\tframe B");
        CHECK(messages[1] == "second\n\tframe C");
    }
}

TEST_CASE("A run of orphan lines across batches is one error", "[parser_pipeline]")
{
    const TextFixture fixture(
        "\torphan 1\n\n\torphan 2\n\torphan 3\nlevel=info msg=real\n", "test_kv_orphan_run_edges.log"
    );
    for (const size_t batchBytes : {size_t{1}, size_t{12}, size_t{0}})
    {
        ParserOptions options;
        options.threads = 2;
        options.batchSizeBytes = batchBytes;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        ParseKeyValueLines(source, sink, options, {.multiline = true});

        const auto errors = ErrorsOf(sink);
        INFO("batch bytes " << batchBytes);
        REQUIRE(errors.size() == 1);
        CHECK(errors[0].firstLine == 1);
        CHECK(errors[0].lastLine == 4);
        CHECK(errors[0].message == "3 orphaned continuation lines dropped.");
        CHECK(MessagesOf(sink) == std::vector<std::string>{"real"});
    }
}

TEST_CASE("A run of dropped lines across batches is one error", "[parser_pipeline]")
{
    const TextFixture fixture("a=1\n  one\n  two\n  three\nb=2\n  four\n", "test_kv_dropped_run_edges.log");
    for (const size_t batchBytes : {size_t{1}, size_t{5}, size_t{0}})
    {
        ParserOptions options;
        options.threads = 2;
        options.batchSizeBytes = batchBytes;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        ParseKeyValueLines(source, sink, options, {.multiline = true, .targetless = true});

        const auto errors = ErrorsOf(sink);
        INFO("batch bytes " << batchBytes);
        REQUIRE(errors.size() == 2);
        CHECK(errors[0].firstLine == 2);
        CHECK(errors[0].lastLine == 4);
        CHECK(errors[0].message == "3 continuation lines dropped: target field is not present in the record.");
        CHECK(errors[1].firstLine == 6);
        CHECK(errors[1].lastLine == 6);
        CHECK(errors[1].message == "1 continuation line dropped: target field is not present in the record.");
    }
}

TEST_CASE("A stop while a record is carried reports a complete prefix", "[parser_pipeline]")
{
    std::string content;
    for (int i = 0; i < 2500; ++i)
    {
        content += "index=" + std::to_string(i) + "\n";
    }
    std::string frames;
    content += "level=info msg=tail\n";
    for (int i = 0; i < 3000; ++i)
    {
        content += "\tframe " + std::to_string(i) + "\n";
        frames += "\n\tframe " + std::to_string(i);
    }
    const TextFixture fixture(content, "test_kv_carry_stop.log");

    struct StoppingSink : CollectingSink
    {
        StopSource stop;
        void OnBatch(RowBatch batch) override
        {
            CollectingSink::OnBatch(std::move(batch));
            stop.RequestStop();
        }
    };

    ParserOptions options;
    options.threads = 2;
    options.batchSizeBytes = 64;
    StoppingSink sink;
    options.stopToken = sink.stop.GetToken();
    FileLineSource source(fixture.Path());
    ParseKeyValueLines(source, sink, options, {.multiline = true});

    CHECK(sink.finishedCalls == 1);
    // Whatever was read of the last record is delivered as one row, with an unbroken run of its continuation lines.
    for (const std::string &message : MessagesOf(sink))
    {
        if (message.starts_with("tail"))
        {
            REQUIRE(message.size() >= 4);
            const std::string_view rest = std::string_view(message).substr(4);
            CHECK(std::string_view(frames).starts_with(rest));
        }
    }
}

TEST_CASE("An exception in a later batch still delivers the carried record whole", "[parser_pipeline]")
{
    const TextFixture fixture(
        "level=info msg=first\n\tframe A\n\tframe B\nthrow now\nlevel=info msg=never\n", "test_kv_carry_throw.log"
    );
    ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 1;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    CHECK_THROWS_MATCHES(
        ParseKeyValueLines(source, sink, options, {.multiline = true}),
        std::runtime_error,
        Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("decoder failure"))
    );

    CHECK(sink.finishedCalls == 1);
    bool failureReported = false;
    for (const ParseError &error : ErrorsOf(sink))
    {
        failureReported = failureReported || error.message.contains("decoder failure");
    }
    CHECK(failureReported);
    // A row for the record, if one was delivered, holds the header and a prefix of its continuation lines.
    const std::string full = "first\n\tframe A\n\tframe B";
    for (const std::string &message : MessagesOf(sink))
    {
        CHECK(std::string_view(full).starts_with(message));
    }
}

namespace
{

std::vector<std::string> RawLinesOfParse(const std::filesystem::path &path, std::size_t batchSizeBytes)
{
    FileLineSource source(path);
    CollectingSink sink;
    sink.fileSource = &source;
    ParserOptions options;
    options.batchSizeBytes = batchSizeBytes;
    ParseFile(source, LogfmtSpec(), sink, options);

    std::vector<std::string> raw;
    raw.reserve(sink.RowCount());
    for (const LogLine *line : sink.Lines())
    {
        raw.push_back(source.RawLine(line->LineId()));
    }
    return raw;
}

} // namespace

TEST_CASE("Raw lines stay aligned when batches contain no records", "[parser_pipeline]")
{
    const test_common::TempDir dir("raw_lines");
    std::string text = "id=0 msg=first\n";
    for (int i = 0; i < 40; ++i)
    {
        text += "bad=\"unterminated " + std::to_string(i) + "\n";
    }
    text += "id=1 msg=after\n  continued\nbad=\"x\nid=2 msg=last\n";
    const std::filesystem::path path = dir.Write("mixed.logfmt", text);

    const std::vector<std::string> expected = {"id=0 msg=first", "id=1 msg=after\n  continued", "id=2 msg=last"};
    const std::size_t batchSize = GENERATE(16U, 64U, 128U, 256U, 1024U, 65536U);
    INFO("batchSizeBytes = " << batchSize);
    CHECK(RawLinesOfParse(path, batchSize) == expected);
}

TEST_CASE("The stream loop drops an oversized line and resumes after it", "[parser_pipeline]")
{
    std::string bytes = "a=1\n" + std::string(100000, 'x') + "\na=2\n";
    InMemoryBytesProducer producer(std::move(bytes));
    StreamLineSource source("<test>");
    CollectingSink sink;
    ParserOptions options;
    options.maxLineBytes = 1024;
    ParseStream(producer, source, LogfmtSpec(), sink, options);

    CHECK(sink.RowCount() == 2);
    const auto errors = sink.Errors();
    REQUIRE(errors.size() == 1);
    CHECK(FormatParseError(errors[0]).starts_with("Error on line 2:"));
    CHECK(source.RawLine(2) == "a=2");
}

TEST_CASE("The stream loop bounds a record's continuation bytes", "[parser_pipeline]")
{
    std::string bytes = "a=first\n";
    for (int i = 0; i < 1000; ++i)
    {
        bytes += "  continuation line\n";
    }
    bytes += "a=second\n";
    InMemoryBytesProducer producer(std::move(bytes));
    StreamLineSource source("<test>");
    CollectingSink sink;
    ParserOptions options;
    options.maxLineBytes = 1024;
    ParseStream(producer, source, LogfmtSpec(), sink, options);

    CHECK(sink.RowCount() == 2);
    CHECK(source.RawLine(1).size() <= 2 * options.maxLineBytes);
    const auto errors = sink.Errors();
    REQUIRE(errors.size() == 1);
    // One error covers the whole run of lines that did not fit, from the first of them to the last.
    CHECK(errors[0].lastLine == 1001);
    CHECK(errors[0].message.ends_with("continuation lines dropped: the record reached the 1024-byte limit."));
}
