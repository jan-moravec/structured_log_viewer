#include <loglib_test/common.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/internal/record_assembler.hpp>
#include <loglib/parse/internal/static_parser_pipeline.hpp>
#include <loglib/parse/internal/streaming_parse_loop.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/time/internal/timestamp_promotion.hpp>

#include <test_common/log_line_debug.hpp>
#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <oneapi/tbb/global_control.h>
#include <oneapi/tbb/info.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib_test;

using loglib::Column;
using loglib::ColumnType;
using loglib::FileLineSource;
using loglib::KeyIndex;
using loglib::LogConfiguration;
using loglib::LogLine;
using loglib::LogValue;
using loglib::MultiLineRecordSpan;
using loglib::ParseFile;
using loglib::ParserOptions;
using loglib::ParseSink;
using loglib::ParseStream;
using loglib::RowBatch;
using loglib::StreamLineSource;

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
        std::string_view line,
        loglib::internal::LineContext &ctx,
        std::vector<loglib::CompactLogValue> &out,
        std::string &error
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

        loglib::KeyId lastSourceOrderKey = loglib::INVALID_KEY_ID;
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

            const loglib::KeyId keyId = loglib::internal::InternKeyVia(keyView, ctx.keys, ctx.keyCache);

            // Park the value bytes in the owned-bytes buffer and record an `OwnedString` compact value pointing at
            // them.
            const uint64_t offset = ctx.ownedBytes.size();
            ctx.ownedBytes.append(valueView.data(), valueView.size());
            const auto val = loglib::CompactLogValue::MakeOwnedString(offset, static_cast<uint32_t>(valueView.size()));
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

    [[nodiscard]] loglib::KeyId ContinuationTarget() const noexcept
    {
        return mMultiline && !mTargetless ? mContinuationTarget : loglib::INVALID_KEY_ID;
    }

private:
    bool mMultiline;
    bool mTargetless;
    loglib::KeyId mContinuationTarget = loglib::INVALID_KEY_ID;
};

class KeyValueLineParser
{
public:
    static void Parse(FileLineSource &source, ParseSink &sink, const loglib::ParserOptions &options)
    {
        loglib::internal::RunStaticParserPipeline<KeyValueLineDecoder>(source, sink, options, [] {
            return KeyValueLineDecoder(false);
        });
    }
};

class MultilineKeyValueLineParser
{
public:
    static void Parse(FileLineSource &source, ParseSink &sink, const loglib::ParserOptions &options)
    {
        loglib::internal::RunStaticParserPipeline<KeyValueLineDecoder>(source, sink, options, [] {
            return KeyValueLineDecoder(true);
        });
    }
};

class TargetlessKeyValueLineParser
{
public:
    static void Parse(FileLineSource &source, ParseSink &sink, const loglib::ParserOptions &options)
    {
        loglib::internal::RunStaticParserPipeline<KeyValueLineDecoder>(source, sink, options, [] {
            return KeyValueLineDecoder(true, true);
        });
    }
};

/// Test fixture: writes the given lines to disk so they can be mmap'd by `FileLineSource`.
class TempTextFile
{
public:
    explicit TempTextFile(const std::string &content, std::string filePath = "test_kv.log")
        : mFilePath(std::move(filePath)), mFsPath(mFilePath)
    {
        std::ofstream file(mFsPath, std::ios::binary);
        REQUIRE(file.is_open());
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
    }

    // NOLINTNEXTLINE(bugprone-exception-escape): MSVC may model throwing paths through STL; teardown ignores errors via
    // `error_code`.
    ~TempTextFile() noexcept
    {
        std::error_code ec;
        std::filesystem::remove(mFsPath, ec);
    }

    TempTextFile(const TempTextFile &) = delete;
    TempTextFile &operator=(const TempTextFile &) = delete;
    TempTextFile(TempTextFile &&) = delete;
    TempTextFile &operator=(TempTextFile &&) = delete;

    const std::string &Path() const
    {
        return mFilePath;
    }

private:
    std::string mFilePath;
    std::filesystem::path mFsPath;
};

/// Test sink: gathers every batch the harness emits so cases can assert on the
/// aggregate parsed output, the new-keys diff, and the cancellation flag.
class CollectingSink : public ParseSink
{
public:
    KeyIndex &Keys() override
    {
        return mKeys;
    }
    void OnBatch(RowBatch batch) override
    {
        batches.push_back(std::move(batch));
    }
    void OnFinished(bool wasCancelled) override
    {
        cancelled = wasCancelled;
        ++finishedCount;
    }

    KeyIndex mKeys;
    std::vector<RowBatch> batches;
    bool cancelled = false;
    int finishedCount = 0;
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

// Regression for #4: Stage A used to compute `cursor + batchSize` even when
// that pointer landed more than one past `fileEnd`, which is UB. A
// sub-batchSize file (e.g. a single short line) tripped it on every parse.
// The size-bounded advance form keeps the pointer valid; this test exercises
// the smallest possible non-empty file so the only batch the harness emits
// goes through the `advance == remaining` branch.
TEST_CASE("Mock parser: single sub-batchSize file does not overshoot fileEnd", "[parser_pipeline]")
{
    const TempTextFile fixture("level=info msg=tiny\n", "test_kv_tiny.log");
    loglib::ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 4 * 1024 * 1024; // larger than the file

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    KeyValueLineParser::Parse(source, sink, options);

    REQUIRE(sink.finishedCount == 1);
    REQUIRE_FALSE(sink.cancelled);
    REQUIRE(sink.batches.size() == 1);
    REQUIRE(sink.batches.front().lines.size() == 1);
}

// Regression for #5: the sink contract states the harness always emits at
// least one `OnBatch` (possibly empty) before `OnFinished`. The early-exit
// paths (empty file / `StopRequested` before Stage A starts) used to skip
// `OnBatch` entirely. The two sub-cases below exercise both paths.
TEST_CASE("Mock parser: empty and early-stopped parses still emit one OnBatch", "[parser_pipeline]")
{
    SECTION("Empty file")
    {
        const TempTextFile fixture(std::string{}, "test_kv_empty.log");
        loglib::ParserOptions options;
        options.threads = 1;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        KeyValueLineParser::Parse(source, sink, options);

        CHECK(sink.finishedCount == 1);
        CHECK_FALSE(sink.cancelled);
        REQUIRE(sink.batches.size() == 1);
        CHECK(sink.batches.front().lines.empty());
        CHECK(sink.batches.front().firstLineNumber == 1);
    }

    SECTION("Stop requested before parse starts")
    {
        const TempTextFile fixture("level=info msg=hi\n", "test_kv_stop_before.log");
        loglib::StopSource stopSource;
        stopSource.RequestStop();
        loglib::ParserOptions options;
        options.stopToken = stopSource.GetToken();
        options.threads = 1;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        KeyValueLineParser::Parse(source, sink, options);

        CHECK(sink.finishedCount == 1);
        CHECK(sink.cancelled);
        REQUIRE(sink.batches.size() == 1);
        CHECK(sink.batches.front().lines.empty());
        CHECK(sink.batches.front().firstLineNumber == 1);
    }
}

// Regression for #6: `firstLineNumber` must defer its prime until the
// first non-empty `parsed.lines`, so it never overshoots `lines.front()`.
TEST_CASE("Mock parser: firstLineNumber matches the first line in the batch", "[parser_pipeline]")
{
    // 6 errors then 6 records. `batchSizeBytes = errorBlockBytes - 1` makes
    // Stage A break at the last newline of the error block so the all-error
    // chunk ships first.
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

    const TempTextFile fixture(content, "test_kv_empty_primed.log");
    loglib::ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = errorBlockBytes - 1;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    KeyValueLineParser::Parse(source, sink, options);

    REQUIRE_FALSE(sink.cancelled);
    REQUIRE(!sink.batches.empty());
    for (const auto &b : sink.batches)
    {
        if (!b.lines.empty())
        {
            const size_t firstObservedLine = b.lines.front().LineId();
            CAPTURE(b.firstLineNumber, firstObservedLine);
            // For this fixture (errors-only chunk then records chunk),
            // the prime fires on the records chunk so the values match
            // exactly. The +1 reconciles 1-based vs 0-based numbering.
            CHECK(b.firstLineNumber == firstObservedLine + 1);
        }
    }
}

TEST_CASE("Mock parser: multi-batch parse emits LogLines and newKeys", "[parser_pipeline]")
{
    constexpr size_t RECORD_COUNT = 5'000;
    const TempTextFile fixture(GenerateRecords(RECORD_COUNT));
    loglib::ParserOptions options;
    options.batchSizeBytes = 8 * 1024;
    options.threads = 2;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    KeyValueLineParser::Parse(source, sink, options);

    REQUIRE(sink.finishedCount == 1);
    REQUIRE_FALSE(sink.cancelled);
    REQUIRE(!sink.batches.empty());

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

    LogValue lastIndex = test_common::ValueByName(sink.batches.back().lines.back(), sink.Keys(), "index");
    REQUIRE(std::holds_alternative<std::string>(lastIndex));
    REQUIRE(std::get<std::string>(lastIndex) == std::to_string(RECORD_COUNT - 1));
}

TEST_CASE("Mock parser: per-line errors propagate through RowBatch::errors", "[parser_pipeline]")
{
    std::string content = "level=info msg=ok\n";
    content += "!boom\n";
    content += "level=warn msg=ok2\n";
    content += "!second_error\n";

    const TempTextFile fixture(content);
    loglib::ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 1024 * 1024;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    KeyValueLineParser::Parse(source, sink, options);

    REQUIRE_FALSE(sink.cancelled);

    size_t totalLines = 0;
    std::vector<std::string> allErrors;
    for (const auto &b : sink.batches)
    {
        totalLines += b.lines.size();
        for (const auto &e : b.errors)
        {
            allErrors.push_back(loglib::FormatParseError(e));
        }
    }
    REQUIRE(totalLines == 2);
    REQUIRE(allErrors.size() == 2);
    REQUIRE(allErrors[0].contains("Error on line 2"));
    REQUIRE(allErrors[1].contains("Error on line 4"));
}

// Regression: when errors land past the first Stage A batch, Stage C must
// translate the per-batch-relative line number Stage B emits into the
// absolute (file-wide) line number before the error string reaches the sink.
TEST_CASE(
    "Mock parser: error line numbers stay absolute across multiple pipeline batches",
    "[parser_pipeline][error_line_numbers]"
)
{
    // Build a fixture where every 100th line is malformed, large enough that
    // a tiny `batchSizeBytes` forces several Stage A batches.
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

    const TempTextFile fixture(content, "test_kv_multi_batch_errors.log");
    loglib::ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 4 * 1024;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    KeyValueLineParser::Parse(source, sink, options);

    REQUIRE_FALSE(sink.cancelled);
    REQUIRE(!sink.batches.empty());

    std::vector<std::string> allErrors;
    for (const auto &b : sink.batches)
    {
        for (const auto &e : b.errors)
        {
            allErrors.push_back(loglib::FormatParseError(e));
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

TEST_CASE("Mock parser: cancellation latency bounded by ntokens x batch size", "[parser_pipeline][cancellation]")
{
    constexpr size_t RECORD_COUNT = 200'000;
    const TempTextFile fixture(GenerateRecords(RECORD_COUNT));
    constexpr size_t BATCH_BYTES = 64 * 1024;
    constexpr unsigned int THREADS = 4;

    loglib::ParserOptions options;
    options.batchSizeBytes = BATCH_BYTES;
    options.threads = THREADS;

    struct CancellingSink : CollectingSink
    {
        loglib::StopSource stop;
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
    KeyValueLineParser::Parse(source, sink, options);

    REQUIRE(sink.cancelled);
    const auto latency = sink.finishedAt - sink.requestedAt;
    const auto latencyMs = std::chrono::duration<double, std::milli>(latency).count();

    // The pipeline harness picks `ntokens = 2 * effectiveThreads` by default,
    // so the upper bound on the cancellation latency is roughly
    // `2 * THREADS * BATCH_BYTES` worth of pending work to drain.
    INFO(
        "Cancellation latency = " << latencyMs << " ms (threads=" << THREADS << ", batch=" << BATCH_BYTES << " bytes)"
    );

    REQUIRE(latency >= std::chrono::nanoseconds{0});
    REQUIRE(latencyMs < 2000.0);
}

TEST_CASE("Mock parser: timestamp promotion via shared post-decoding hook", "[parser_pipeline][timestamp]")
{
    InitializeTimezoneData();

    std::string content;
    content += "ts=2024-01-15T10:00:00Z level=info msg=first\n";
    content += "ts=2024-01-15T10:00:01Z level=info msg=second\n";
    content += "ts=2024-01-15T10:00:02Z level=warn msg=third\n";
    const TempTextFile fixture(content);
    auto configuration = std::make_shared<LogConfiguration>();
    Column timeColumn;
    timeColumn.header = "Timestamp";
    timeColumn.keys = {"ts"};
    timeColumn.type = ColumnType::Time;
    timeColumn.parseFormats = {"%FT%TZ"};
    configuration->columns.push_back(timeColumn);

    loglib::ParserOptions options;
    options.columns = configuration->columns;
    options.threads = 1;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    KeyValueLineParser::Parse(source, sink, options);

    size_t promoted = 0;
    size_t totalLines = 0;
    for (const auto &b : sink.batches)
    {
        for (const auto &line : b.lines)
        {
            ++totalLines;
            LogValue v = test_common::ValueByName(line, sink.Keys(), "ts");
            if (std::holds_alternative<loglib::TimeStamp>(v))
            {
                ++promoted;
            }
        }
    }
    REQUIRE(totalLines == 3);
    REQUIRE(promoted == 3);
}

TEST_CASE(
    "Mock parser (multiline): a continuation line in the next batch joins the open record",
    "[parser_pipeline][multiline][cross_batch]"
)
{
    std::string content;
    content += "level=info msg=first\n";
    content += "\tframe A1\n";
    content += "\tframe A2\n";
    content += "level=warn msg=second\n";
    content += "\tframe B1\n";
    content += "\tframe B2\n";

    const TempTextFile fixture(content, "test_kv_multiline_xbatch.log");

    const size_t firstThreeLineBytes = std::string_view("level=info msg=first\n\tframe A1\n\tframe A2\n").size();

    loglib::ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = firstThreeLineBytes;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    MultilineKeyValueLineParser::Parse(source, sink, options);

    REQUIRE_FALSE(sink.cancelled);
    REQUIRE(!sink.batches.empty());

    std::vector<const LogLine *> allLines;
    for (const auto &b : sink.batches)
    {
        for (const auto &line : b.lines)
        {
            allLines.push_back(&line);
        }
    }
    REQUIRE(allLines.size() == 2);

    LogValue msgA = test_common::ValueByName(*allLines[0], sink.Keys(), "msg");
    REQUIRE(std::holds_alternative<std::string>(msgA));
    const std::string &msgAStr = std::get<std::string>(msgA);
    INFO("record A msg: " << msgAStr);
    CHECK(msgAStr.contains("first"));
    CHECK(msgAStr.contains("frame A1"));
    CHECK(msgAStr.contains("frame A2"));

    LogValue msgB = test_common::ValueByName(*allLines[1], sink.Keys(), "msg");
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

TEST_CASE(
    "Mock parser (multiline): leading continuations preserve per-physical-line offsets",
    "[parser_pipeline][multiline][cross_batch]"
)
{
    std::string content;
    content += "level=error msg=first\n";
    content += "\tframe A1\n";
    content += "\tframe A2\n";
    content += "\tframe A3\n";
    content += "level=info msg=second\n";

    const TempTextFile fixture(content, "test_kv_multiline_leading_cont.log");

    loglib::ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = std::string_view("level=error msg=first\n").size();

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    MultilineKeyValueLineParser::Parse(source, sink, options);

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

    LogValue msgA = test_common::ValueByName(*allLines[0], sink.Keys(), "msg");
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

TEST_CASE(
    "Mock parser (multiline): orphan continuation at file start surfaces error", "[parser_pipeline][multiline][orphan]"
)
{
    std::string content;
    content += "\torphan frame at column 0\n";
    content += "level=info msg=real\n";

    const TempTextFile fixture(content, "test_kv_orphan_continuation.log");

    loglib::ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 1024 * 1024;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    MultilineKeyValueLineParser::Parse(source, sink, options);

    REQUIRE_FALSE(sink.cancelled);

    size_t totalLines = 0;
    std::vector<std::string> allErrors;
    for (const auto &b : sink.batches)
    {
        totalLines += b.lines.size();
        for (const auto &e : b.errors)
        {
            allErrors.push_back(loglib::FormatParseError(e));
        }
    }
    CHECK(totalLines == 1);
    REQUIRE(!allErrors.empty());
    INFO("first error: " << allErrors.front());
    CHECK(allErrors.front().contains("1 orphaned continuation line dropped."));
}

TEST_CASE("Mock parser (multiline): final multi-line record commits at EOF", "[parser_pipeline][multiline][eof]")
{
    std::string content;
    content += "level=info msg=only\n";
    content += "\tfollowup 1\n";
    content += "\tfollowup 2\n";

    const TempTextFile fixture(content, "test_kv_multiline_eof.log");

    loglib::ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 1024 * 1024;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    MultilineKeyValueLineParser::Parse(source, sink, options);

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

    LogValue msg = test_common::ValueByName(*allLines[0], sink.Keys(), "msg");
    REQUIRE(std::holds_alternative<std::string>(msg));
    const std::string &msgStr = std::get<std::string>(msg);
    INFO("record msg: " << msgStr);
    CHECK(msgStr.contains("only"));
    CHECK(msgStr.contains("followup 1"));
    CHECK(msgStr.contains("followup 2"));
}

namespace
{

/** @brief A sink that reads the TBB limits inside and outside the parse while the parse delivers its first batch. */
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

TEST_CASE("Static pipeline limits its own threads and not the process", "[parser_pipeline][threads]")
{
    const TempTextFile fixture(GenerateRecords(1000), "test_kv_arena.log");
    loglib::ParserOptions options;
    options.threads = 1;
    const size_t parallelismBefore =
        oneapi::tbb::global_control::active_value(oneapi::tbb::global_control::max_allowed_parallelism);

    ConcurrencyProbeSink sink;
    FileLineSource source(fixture.Path());
    KeyValueLineParser::Parse(source, sink, options);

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
            const LogValue value = test_common::ValueByName(line, sink.Keys(), "msg");
            messages.push_back(std::holds_alternative<std::string>(value) ? std::get<std::string>(value) : "");
        }
    }
    return messages;
}

std::vector<loglib::ParseError> ErrorsOf(const CollectingSink &sink)
{
    std::vector<loglib::ParseError> errors;
    for (const RowBatch &batch : sink.batches)
    {
        errors.insert(errors.end(), batch.errors.begin(), batch.errors.end());
    }
    return errors;
}

std::vector<loglib::MultiLineRecordSpan> SpansOf(const CollectingSink &sink)
{
    std::vector<loglib::MultiLineRecordSpan> spans;
    for (const RowBatch &batch : sink.batches)
    {
        spans.insert(spans.end(), batch.multiLineSpans.begin(), batch.multiLineSpans.end());
    }
    return spans;
}

} // namespace

TEST_CASE(
    "Mock parser (multiline): a record carried over many single-line batches keeps all its lines",
    "[parser_pipeline][multiline][cross_batch]"
)
{
    std::string content = "level=info msg=first\n";
    std::string expected = "first";
    for (int i = 0; i < 40; ++i)
    {
        content += "\tframe " + std::to_string(i) + "\n";
        expected += "\n\tframe " + std::to_string(i);
    }
    content += "level=warn msg=second\n";
    const TempTextFile fixture(content, "test_kv_carry_many.log");

    for (const unsigned threads : {1U, 4U})
    {
        loglib::ParserOptions options;
        options.threads = threads;
        options.batchSizeBytes = 1;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        MultilineKeyValueLineParser::Parse(source, sink, options);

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

TEST_CASE(
    "Mock parser (multiline): a time key found by name is converted on a carried record",
    "[parser_pipeline][multiline][cross_batch][timestamp]"
)
{
    InitializeTimezoneData();
    const std::string content = "ts=2024-01-15T10:00:00Z level=info msg=first\n\tframe A\n\tframe B\n"
                                "ts=2024-01-15T10:00:01Z level=info msg=second\n\tframe C\n";
    const TempTextFile fixture(content, "test_kv_carry_time.log");

    for (const unsigned threads : {1U, 4U})
    {
        loglib::ParserOptions options;
        options.threads = threads;
        options.batchSizeBytes = 1;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        MultilineKeyValueLineParser::Parse(source, sink, options);

        size_t rows = 0;
        for (const RowBatch &batch : sink.batches)
        {
            for (const LogLine &line : batch.lines)
            {
                ++rows;
                CHECK(std::holds_alternative<loglib::TimeStamp>(test_common::ValueByName(line, sink.Keys(), "ts")));
            }
        }
        CHECK(rows == 2);
        const std::vector<std::string> messages = MessagesOf(sink);
        REQUIRE(messages.size() == 2);
        CHECK(messages[0] == "first\n\tframe A\n\tframe B");
        CHECK(messages[1] == "second\n\tframe C");
    }
}

TEST_CASE(
    "Mock parser (multiline): an orphan run that crosses batch edges is one error",
    "[parser_pipeline][multiline][orphan]"
)
{
    const TempTextFile fixture(
        "\torphan 1\n\n\torphan 2\n\torphan 3\nlevel=info msg=real\n", "test_kv_orphan_run_edges.log"
    );
    for (const size_t batchBytes : {size_t{1}, size_t{12}, size_t{0}})
    {
        loglib::ParserOptions options;
        options.threads = 2;
        options.batchSizeBytes = batchBytes;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        MultilineKeyValueLineParser::Parse(source, sink, options);

        const auto errors = ErrorsOf(sink);
        INFO("batch bytes " << batchBytes);
        REQUIRE(errors.size() == 1);
        CHECK(errors[0].firstLine == 1);
        CHECK(errors[0].lastLine == 4);
        CHECK(errors[0].message == "3 orphaned continuation lines dropped.");
        CHECK(MessagesOf(sink) == std::vector<std::string>{"real"});
    }
}

TEST_CASE(
    "Mock parser (multiline): a dropped run that crosses batch edges is one error",
    "[parser_pipeline][multiline][cross_batch]"
)
{
    const TempTextFile fixture("a=1\n  one\n  two\n  three\nb=2\n  four\n", "test_kv_dropped_run_edges.log");
    for (const size_t batchBytes : {size_t{1}, size_t{5}, size_t{0}})
    {
        loglib::ParserOptions options;
        options.threads = 2;
        options.batchSizeBytes = batchBytes;

        CollectingSink sink;
        FileLineSource source(fixture.Path());
        TargetlessKeyValueLineParser::Parse(source, sink, options);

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

TEST_CASE(
    "Mock parser (multiline): a stop while a record is carried reports a complete prefix",
    "[parser_pipeline][multiline][cross_batch][cancellation]"
)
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
    const TempTextFile fixture(content, "test_kv_carry_stop.log");

    struct StoppingSink : CollectingSink
    {
        loglib::StopSource stop;
        void OnBatch(RowBatch batch) override
        {
            CollectingSink::OnBatch(std::move(batch));
            stop.RequestStop();
        }
    };

    loglib::ParserOptions options;
    options.threads = 2;
    options.batchSizeBytes = 64;
    StoppingSink sink;
    options.stopToken = sink.stop.GetToken();
    FileLineSource source(fixture.Path());
    MultilineKeyValueLineParser::Parse(source, sink, options);

    CHECK(sink.finishedCount == 1);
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

TEST_CASE(
    "Mock parser (multiline): an exception in a later batch still delivers a complete carried record",
    "[parser_pipeline][multiline][cross_batch]"
)
{
    const TempTextFile fixture(
        "level=info msg=first\n\tframe A\n\tframe B\nthrow now\nlevel=info msg=never\n", "test_kv_carry_throw.log"
    );
    loglib::ParserOptions options;
    options.threads = 1;
    options.batchSizeBytes = 1;

    CollectingSink sink;
    FileLineSource source(fixture.Path());
    CHECK_THROWS_AS(MultilineKeyValueLineParser::Parse(source, sink, options), std::runtime_error);

    CHECK(sink.finishedCount == 1);
    bool failureReported = false;
    for (const loglib::ParseError &error : ErrorsOf(sink))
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

/// Applies each batch to the file the way a consumer does, one flush at a time.
class CoalescingFileSink : public ParseSink
{
public:
    explicit CoalescingFileSink(FileLineSource &file)
        : mFile(&file)
    {
    }

    KeyIndex &Keys() override
    {
        return mKeys;
    }
    void OnBatch(RowBatch batch) override
    {
        mFile->AppendLineOffsets(batch.localLineOffsets);
        for (const MultiLineRecordSpan &span : batch.multiLineSpans)
        {
            mFile->RegisterMultiLineRecord(span.headerLineId, span.lastLineId);
        }
        std::ranges::move(batch.lines, std::back_inserter(lines));
    }
    void OnFinished(bool /*cancelled*/) override
    {
    }

    std::vector<LogLine> lines;

private:
    FileLineSource *mFile;
    KeyIndex mKeys;
};

std::vector<std::string> RawLinesOfParse(const std::filesystem::path &path, std::size_t batchSizeBytes)
{
    FileLineSource source(path);
    CoalescingFileSink sink(source);
    ParserOptions options;
    options.batchSizeBytes = batchSizeBytes;
    ParseFile(source, LogfmtSpec(), sink, options);

    std::vector<std::string> raw;
    raw.reserve(sink.lines.size());
    for (const LogLine &line : sink.lines)
    {
        raw.push_back(source.RawLine(line.LineId()));
    }
    return raw;
}

class LineCollectingSink : public ParseSink
{
public:
    KeyIndex &Keys() override
    {
        return keys;
    }
    void OnBatch(RowBatch batch) override
    {
        std::ranges::move(batch.lines, std::back_inserter(lines));
        std::ranges::move(batch.errors, std::back_inserter(errors));
    }
    void OnFinished(bool /*cancelled*/) override
    {
    }

    KeyIndex keys;
    std::vector<LogLine> lines;
    std::vector<loglib::ParseError> errors;
};

} // namespace

TEST_CASE("Raw lines stay aligned when batches contain no records", "[parser_pipeline][raw_lines][regression]")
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

TEST_CASE(
    "The stream loop drops an oversized line and resumes after it", "[parser_pipeline][stream][limits][regression]"
)
{
    std::string bytes = "a=1\n" + std::string(100000, 'x') + "\na=2\n";
    InMemoryBytesProducer producer(std::move(bytes));
    StreamLineSource source("<test>");
    LineCollectingSink sink;
    ParserOptions options;
    options.maxLineBytes = 1024;
    ParseStream(producer, source, LogfmtSpec(), sink, options);

    CHECK(sink.lines.size() == 2);
    REQUIRE(sink.errors.size() == 1);
    CHECK(loglib::FormatParseError(sink.errors[0]).starts_with("Error on line 2:"));
    CHECK(source.RawLine(2) == "a=2");
}

TEST_CASE("The stream loop bounds a record's continuation bytes", "[parser_pipeline][stream][limits][regression]")
{
    std::string bytes = "a=first\n";
    for (int i = 0; i < 1000; ++i)
    {
        bytes += "  continuation line\n";
    }
    bytes += "a=second\n";
    InMemoryBytesProducer producer(std::move(bytes));
    StreamLineSource source("<test>");
    LineCollectingSink sink;
    ParserOptions options;
    options.maxLineBytes = 1024;
    ParseStream(producer, source, LogfmtSpec(), sink, options);

    CHECK(sink.lines.size() == 2);
    CHECK(source.RawLine(1).size() <= 2 * options.maxLineBytes);
    REQUIRE(sink.errors.size() == 1);
    // One error covers the whole run of lines that did not fit, from the first of them to the last.
    CHECK(sink.errors[0].lastLine == 1001);
    CHECK(sink.errors[0].message.ends_with("continuation lines dropped: the record reached the 1024-byte limit."));
}
