#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/tables.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/error.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/line_source.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>
#include <fmt/format.h>
#include <oneapi/tbb/task_arena.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <numeric>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace loglib_test;

using loglib::ExportFormat;
using loglib::ExportRequest;
using namespace loglib;

namespace
{

class ThrowOnNthWriteSink : public loglib::ExportSink
{
public:
    explicit ThrowOnNthWriteSink(std::size_t failOnWrite) noexcept
        : mFailOnWrite(failOnWrite)
    {
    }

    void Write(std::string_view bytes) override
    {
        if (mWriteCount == mFailOnWrite)
        {
            ++mWriteCount;
            throw std::runtime_error("simulated disk full");
        }
        ++mWriteCount;
        mBuffer.append(bytes.data(), bytes.size());
    }
    void Finish() override
    {
        mFinished = true;
    }
    [[nodiscard]] std::size_t WriteCount() const noexcept
    {
        return mWriteCount;
    }
    [[nodiscard]] const std::string &Bytes() const noexcept
    {
        return mBuffer;
    }
    [[nodiscard]] bool Finished() const noexcept
    {
        return mFinished;
    }

private:
    std::size_t mFailOnWrite;
    std::size_t mWriteCount = 0;
    std::string mBuffer;
    bool mFinished = false;
};

class ThrowingLineSource final : public loglib::LineSource
{
public:
    enum class ThrowMode
    {
        None,
        OutOfRange,
        RuntimeError,
        LogicError,
    };

    ThrowingLineSource(std::filesystem::path displayName, std::unordered_map<std::size_t, ThrowMode> perLine)
        : mPath(std::move(displayName)), mPerLine(std::move(perLine))
    {
    }

    [[nodiscard]] const std::filesystem::path &Path() const noexcept override
    {
        return mPath;
    }
    [[nodiscard]] std::string RawLine(std::size_t lineId) const override
    {
        auto it = mPerLine.find(lineId);
        const ThrowMode mode = (it == mPerLine.end()) ? ThrowMode::None : it->second;
        switch (mode)
        {
        case ThrowMode::None:
            return std::string("line ") + std::to_string(lineId);
        case ThrowMode::OutOfRange:
            throw std::out_of_range("evicted");
        case ThrowMode::RuntimeError:
            throw std::runtime_error("backing store gone");
        case ThrowMode::LogicError:
            throw std::logic_error("bogus lineId");
        }
        return {};
    }
    [[nodiscard]] std::string_view ResolveSlice(
        std::uint64_t /*ownerId*/, std::uint32_t /*offset*/, std::size_t /*length*/
    ) const noexcept override
    {
        return {};
    }
    [[nodiscard]] std::string_view ResolveOwned(
        std::uint64_t /*ownerId*/, std::uint32_t /*offset*/, std::size_t /*length*/
    ) const noexcept override
    {
        return {};
    }
    [[nodiscard]] std::span<const char> StableBytes() const noexcept override
    {
        return {};
    }
    std::uint64_t AppendOwnedBytes(std::size_t /*lineId*/, std::string_view /*bytes*/) override
    {
        return 0;
    }

private:
    std::filesystem::path mPath;
    std::unordered_map<std::size_t, ThrowMode> mPerLine;
};

loglib::LogTable BuildFixtureTable(std::vector<std::string> rawLines, std::size_t rowCount, bool extraFields = false)
{
    auto stream = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("fixture.jsonl"));
    for (auto &raw : rawLines)
    {
        stream->AppendLine(std::move(raw), {});
    }
    auto *sourcePtr = stream.get();

    loglib::KeyIndex keys;
    std::vector<loglib::LogLine> lines;
    lines.reserve(rowCount);

    const loglib::TimeStamp t0{std::chrono::microseconds(1700000000000000LL)};
    if (extraFields)
    {
        // Intern the extra keys in a fixed order: a row is an unordered map, so the order of its keys differs by
        // platform, and the columns the table adds for these keys follow the order they were first seen.
        static_cast<void>(keys.GetOrInsert("extra_a"));
        static_cast<void>(keys.GetOrInsert("extra_b"));
    }
    for (std::size_t i = 0; i < rowCount; ++i)
    {
        loglib_test::Fields map;
        map.emplace_back("ts", loglib::TimeStamp{t0 + std::chrono::microseconds(static_cast<std::int64_t>(i * 1000))});
        const auto levelSlot = i % 3;
        const char *levelText = "error";
        if (levelSlot == 0)
        {
            levelText = "info";
        }
        else if (levelSlot == 1)
        {
            levelText = "warn";
        }
        map.emplace_back("level", std::string(levelText));
        map.emplace_back("message", std::string("hello, \"world\"\n#") + std::to_string(i));
        map.emplace_back("count", static_cast<std::int64_t>(i));
        map.emplace_back("ratio", static_cast<double>(i) * 0.5);
        map.emplace_back("ok", (i % 2 == 0));
        if (extraFields)
        {
            // Fields that no column lists.
            map.emplace_back("extra_b", std::string("b"));
            map.emplace_back("extra_a", std::string("a"));
        }
        lines.push_back(loglib_test::MakeLine(map, keys, *sourcePtr, i + 1));
    }

    loglib::LogData data(std::move(stream), std::move(lines), std::move(keys));

    loglib::LogConfiguration config;
    config.columns.push_back(
        {.header = "Time",
         .keys = {"ts"},
         .printFormat = "%FT%T",
         .type = loglib::ColumnType::Time,
         .parseFormats = {"%FT%T"}}
    );
    config.columns.push_back(
        {.header = "Level", .keys = {"level"}, .printFormat = "{}", .type = loglib::ColumnType::String}
    );
    config.columns.push_back(
        {.header = "Message", .keys = {"message"}, .printFormat = "{}", .type = loglib::ColumnType::String}
    );
    config.columns.push_back(
        {.header = "Count", .keys = {"count"}, .printFormat = "{}", .type = loglib::ColumnType::Integer}
    );
    config.columns.push_back(
        {.header = "Ratio", .keys = {"ratio"}, .printFormat = "{}", .type = loglib::ColumnType::Floating}
    );
    config.columns.push_back(
        {.header = "OK", .keys = {"ok"}, .printFormat = "{}", .type = loglib::ColumnType::Boolean}
    );

    loglib::ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    return loglib_test::TableFromData(std::move(data), std::move(manager));
}

std::vector<std::string> SplitNonEmptyLines(std::string_view text)
{
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size())
    {
        const auto nl = text.find('\n', start);
        if (nl == std::string_view::npos)
        {
            lines.emplace_back(text.substr(start));
            break;
        }
        if (nl > start)
        {
            lines.emplace_back(text.substr(start, nl - start));
        }
        start = nl + 1;
    }
    return lines;
}

} // namespace

TEST_CASE("exports: JSON Lines emits typed values per row", "[exports][row_exporter]")
{
    std::vector<std::string> raws = {
        R"({"ts":"2023-11-14T22:13:20","level":"info","message":"first"})",
        R"({"ts":"2023-11-14T22:13:20.001000","level":"warn","message":"second"})",
    };
    const auto table = BuildFixtureTable(std::move(raws), 2);

    std::vector<std::size_t> rows = {0, 1};
    std::vector<std::size_t> cols = {0, 1, 2, 3, 4, 5};
    ExportRequest source{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = true,
        .includeHeaderRow = false,
    };

    loglib_test::StringExportSink sink;
    source.format = ExportFormat::JsonLines;
    loglib::ExportRows(source, sink);

    const auto lines = SplitNonEmptyLines(sink.Bytes());
    REQUIRE(lines.size() == 2);
    REQUIRE(lines[0].contains("\"count\":0"));
    REQUIRE(lines[0].contains("\"ok\":true"));
    REQUIRE(lines[0].contains("\"ratio\":0.0"));
    REQUIRE(lines[0].contains("\"ts\":\"2023-11-14T22:13:20"));
    REQUIRE(lines[1].contains("\"count\":1"));
    REQUIRE(lines[1].contains("\"ok\":false"));
    REQUIRE(lines[1].contains("\"ratio\":0.5"));
    REQUIRE(lines[0].contains("\\\"world\\\""));
    REQUIRE(lines[0].contains("\\n#0"));
}

TEST_CASE("exports: JSON Lines writes fields in column order", "[exports][row_exporter]")
{
    std::vector<std::string> raws = {"first", "second"};
    auto table = BuildFixtureTable(std::move(raws), 2, true);

    const auto exportFirstRow = [&table] {
        std::vector<std::size_t> rows = {0};
        std::vector<std::size_t> cols = {0, 1, 2, 3, 4, 5};
        ExportRequest source{
            .table = &table,
            .rows = rows,
            .columns = cols,
            .includeAllFieldsForJson = true,
            .includeHeaderRow = false,
        };
        loglib_test::StringExportSink sink;
        source.format = ExportFormat::JsonLines;
        loglib::ExportRows(source, sink);
        const auto lines = SplitNonEmptyLines(sink.Bytes());
        REQUIRE(lines.size() == 1);
        // The keys of the fields, in the order they were written.
        std::vector<std::string> order;
        for (const char *key : {"ts", "level", "message", "count", "ratio", "ok", "extra_a", "extra_b"})
        {
            const auto position = lines[0].find(std::string("\"") + key + "\":");
            REQUIRE(position != std::string::npos);
            order.emplace_back(key);
        }
        std::ranges::sort(order, {}, [&lines](const std::string &key) {
            return lines[0].find(std::string("\"") + key + "\":");
        });
        return order;
    };

    const std::vector<std::string> original = {"ts", "level", "message", "count", "ratio", "ok", "extra_a", "extra_b"};
    CHECK(exportFirstRow() == original);

    table.MoveColumn(5, 0);
    const std::vector<std::string> moved = {"ok", "ts", "level", "message", "count", "ratio", "extra_a", "extra_b"};
    CHECK(exportFirstRow() == moved);

    table.MoveColumn(0, 3);
    const std::vector<std::string> movedAgain = {
        "ts",
        "level",
        "message",
        "ok",
        "count",
        "ratio",
        "extra_a",
        "extra_b",
    };
    CHECK(exportFirstRow() == movedAgain);
}

TEST_CASE("exports: JSON Lines round-trips synthetic rows", "[exports][row_exporter]")
{
    constexpr std::size_t ROW_COUNT = 10000;
    std::vector<std::string> raws;
    raws.reserve(ROW_COUNT);
    for (std::size_t i = 0; i < ROW_COUNT; ++i)
    {
        raws.push_back(std::string("row ") + std::to_string(i));
    }
    const auto table = BuildFixtureTable(std::move(raws), ROW_COUNT);

    std::vector<std::size_t> rows(ROW_COUNT);
    std::iota(rows.begin(), rows.end(), 0);
    std::vector<std::size_t> cols;
    ExportRequest source{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = true,
        .includeHeaderRow = false,
    };

    loglib_test::StringExportSink sink;
    source.format = ExportFormat::JsonLines;
    loglib::ExportRows(source, sink);

    const auto &full = sink.Bytes();
    const auto lineCount = static_cast<std::size_t>(std::count(full.begin(), full.end(), '\n'));
    REQUIRE(lineCount == ROW_COUNT);

    const auto firstNl = full.find('\n');
    REQUIRE(firstNl != std::string::npos);
    const std::string first = full.substr(0, firstNl);
    REQUIRE(first.front() == '{');
    REQUIRE(first.back() == '}');
    for (const char *key : {"\"ts\"", "\"level\"", "\"message\"", "\"count\"", "\"ratio\"", "\"ok\""})
    {
        REQUIRE(first.contains(key));
    }
}

TEST_CASE("exports: CSV quoting follows RFC 4180", "[exports][row_exporter]")
{
    std::vector<std::string> raws = {"raw1"};
    const auto table = BuildFixtureTable(std::move(raws), 1);

    std::vector<std::size_t> rows = {0};
    std::vector<std::size_t> cols = {1, 2};
    ExportRequest source{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = true,
        .includeHeaderRow = false,
    };
    loglib_test::StringExportSink sink;
    source.format = ExportFormat::Csv;
    loglib::ExportRows(source, sink);

    REQUIRE(sink.Bytes().contains("info,\"hello, \"\"world\"\""));
}

TEST_CASE("exports: CSV header row respects includeHeaderRow", "[exports][row_exporter]")
{
    std::vector<std::string> raws = {"raw1"};
    const auto table = BuildFixtureTable(std::move(raws), 1);

    std::vector<std::size_t> rows = {0};
    std::vector<std::size_t> cols = {1, 3};

    {
        ExportRequest src{
            .table = &table,
            .rows = rows,
            .columns = cols,
            .includeAllFieldsForJson = false,
            .includeHeaderRow = true,
        };
        loglib_test::StringExportSink sink;
        src.format = ExportFormat::Csv;
        loglib::ExportRows(src, sink);
        REQUIRE(sink.Bytes().starts_with("Level,Count\n"));
    }
    {
        ExportRequest src{
            .table = &table,
            .rows = rows,
            .columns = cols,
            .includeAllFieldsForJson = false,
            .includeHeaderRow = false,
        };
        loglib_test::StringExportSink sink;
        src.format = ExportFormat::Csv;
        loglib::ExportRows(src, sink);
        REQUIRE_FALSE(sink.Bytes().starts_with("Level,"));
    }
}

TEST_CASE("exports: CSV formula-injection cells are quoted and prefixed", "[exports][row_exporter]")
{
    std::vector<std::string> raws = {"raw1", "raw2", "raw3", "raw4"};
    auto stream = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("fixture.csv"));
    for (auto &raw : raws)
    {
        stream->AppendLine(std::move(raw), {});
    }
    auto *sourcePtr = stream.get();

    loglib::KeyIndex keys;
    std::vector<loglib::LogLine> lines;
    const std::array<std::string, 4> payloads = {
        std::string("=cmd|'/c calc'!A1"),
        std::string("@SUM(1+1)"),
        std::string("+2+3"),
        std::string("-42"),
    };
    for (std::size_t i = 0; i < payloads.size(); ++i)
    {
        loglib_test::Fields map;
        map.emplace_back("message", payloads[i]);
        lines.push_back(loglib_test::MakeLine(map, keys, *sourcePtr, i + 1));
    }
    loglib::LogData data(std::move(stream), std::move(lines), std::move(keys));

    loglib::LogConfiguration config;
    config.columns.push_back(
        {.header = "Message", .keys = {"message"}, .printFormat = "{}", .type = loglib::ColumnType::String}
    );
    loglib::ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    const loglib::LogTable table = loglib_test::TableFromData(std::move(data), std::move(manager));

    std::vector<std::size_t> rows = {0, 1, 2, 3};
    std::vector<std::size_t> cols = {0};
    ExportRequest src{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = false,
        .includeHeaderRow = false,
    };

    loglib_test::StringExportSink sink;
    src.format = ExportFormat::Csv;
    loglib::ExportRows(src, sink);

    const auto outLines = SplitNonEmptyLines(sink.Bytes());
    REQUIRE(outLines.size() == 4);
    REQUIRE(outLines[0] == "\"'=cmd|'/c calc'!A1\"");
    REQUIRE(outLines[1] == "\"'@SUM(1+1)\"");
    REQUIRE(outLines[2] == "+2+3");
    REQUIRE(outLines[3] == "-42");
}

TEST_CASE("exports: JSON Lines keeps a trailing .0 on whole-valued doubles", "[exports][row_exporter]")
{
    std::vector<std::string> raws = {"row 0", "row 1", "row 2", "row 3"};
    auto stream = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("fixture.jsonl"));
    for (auto &raw : raws)
    {
        stream->AppendLine(std::move(raw), {});
    }
    auto *sourcePtr = stream.get();

    loglib::KeyIndex keys;
    std::vector<loglib::LogLine> lines;
    const std::array<double, 4> values = {0.0, 1.0, -3.0, 2.5};
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        loglib_test::Fields map;
        map.emplace_back("value", values[i]);
        lines.push_back(loglib_test::MakeLine(map, keys, *sourcePtr, i + 1));
    }
    loglib::LogData data(std::move(stream), std::move(lines), std::move(keys));

    loglib::LogConfiguration config;
    config.columns.push_back(
        {.header = "Value", .keys = {"value"}, .printFormat = "{}", .type = loglib::ColumnType::Floating}
    );
    loglib::ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    const loglib::LogTable table = loglib_test::TableFromData(std::move(data), std::move(manager));

    std::vector<std::size_t> rows = {0, 1, 2, 3};
    std::vector<std::size_t> cols;
    ExportRequest src{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = true,
        .includeHeaderRow = false,
    };

    loglib_test::StringExportSink sink;
    src.format = ExportFormat::JsonLines;
    loglib::ExportRows(src, sink);

    const auto outLines = SplitNonEmptyLines(sink.Bytes());
    REQUIRE(outLines.size() == 4);
    REQUIRE(outLines[0].contains("\"value\":0.0"));
    REQUIRE(outLines[1].contains("\"value\":1.0"));
    REQUIRE(outLines[2].contains("\"value\":-3.0"));
    REQUIRE(outLines[3].contains("\"value\":2.5"));
}

TEST_CASE("exports: JSON Lines escapes strings and writes numbers as JSON requires", "[exports][row_exporter]")
{
    const std::vector<std::string> texts = {
        "plain",
        "",
        "say \"hi\"",
        "back\\slash",
        "tab\tnew\nline\r\b\f",
        std::string("\x01\x1f control", 10),
        "mix \"a\\b\"\x02 end",
        "\xc5\xbelu\xc5\xa5ou\xc4\x8dk\xc3\xbd",
        "\"",
        "\\",
        "a\"",
        "\"a",
    };
    const auto expectedEscape = [](const std::string &text) {
        std::string out;
        for (const char c : text)
        {
            const auto ch = static_cast<unsigned char>(c);
            switch (c)
            {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (ch < 0x20)
                {
                    out += fmt::format("\\u{:04x}", static_cast<unsigned>(ch));
                }
                else
                {
                    out.push_back(c);
                }
            }
        }
        return out;
    };

    auto stream = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("fixture.jsonl"));
    for (std::size_t i = 0; i < texts.size(); ++i)
    {
        stream->AppendLine("raw", {});
    }
    auto *sourcePtr = stream.get();

    loglib::KeyIndex keys;
    std::vector<loglib::LogLine> lines;
    for (std::size_t i = 0; i < texts.size(); ++i)
    {
        loglib_test::Fields map;
        map.emplace_back("a_text", texts[i]);
        map.emplace_back("b_signed", (i % 2 == 0) ? std::numeric_limits<std::int64_t>::min() : std::int64_t{-7});
        map.emplace_back("c_unsigned", std::numeric_limits<std::uint64_t>::max());
        map.emplace_back("d_flag", i % 2 == 0);
        lines.push_back(loglib_test::MakeLine(map, keys, *sourcePtr, i + 1));
    }
    loglib::LogData data(std::move(stream), std::move(lines), std::move(keys));

    loglib::LogConfiguration config;
    for (const char *key : {"a_text", "b_signed", "c_unsigned", "d_flag"})
    {
        config.columns.push_back({.header = key, .keys = {key}, .printFormat = "{}", .type = loglib::ColumnType::Any});
    }
    loglib::ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    const loglib::LogTable table = loglib_test::TableFromData(std::move(data), std::move(manager));

    std::vector<std::size_t> rows(texts.size());
    std::iota(rows.begin(), rows.end(), std::size_t{0});
    std::vector<std::size_t> cols;
    ExportRequest src{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = true,
        .includeHeaderRow = false,
    };

    loglib_test::StringExportSink sink;
    src.format = ExportFormat::JsonLines;
    loglib::ExportRows(src, sink);

    const auto outLines = SplitNonEmptyLines(sink.Bytes());
    REQUIRE(outLines.size() == texts.size());
    for (std::size_t i = 0; i < texts.size(); ++i)
    {
        const std::string expected = R"({"a_text":")" + expectedEscape(texts[i]) + R"(","b_signed":)" +
                                     (i % 2 == 0 ? "-9223372036854775808" : "-7") +
                                     R"(,"c_unsigned":18446744073709551615,"d_flag":)" +
                                     (i % 2 == 0 ? "true" : "false") + "}";
        INFO("row " << i);
        CHECK(outLines[i] == expected);
    }
}

TEST_CASE("exports: Markdown escapes pipes and collapses newlines", "[exports][row_exporter]")
{
    const std::vector<std::string> raws = {"raw1"};
    auto stream = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("fixture.md"));
    stream->AppendLine("raw1", {});
    auto *sourcePtr = stream.get();

    loglib::KeyIndex keys;
    std::vector<loglib::LogLine> lines;
    loglib_test::Fields map;
    map.emplace_back("message", std::string("a | b\nnewline"));
    lines.push_back(loglib_test::MakeLine(map, keys, *sourcePtr, 1));
    loglib::LogData data(std::move(stream), std::move(lines), std::move(keys));

    loglib::LogConfiguration config;
    config.columns.push_back(
        {.header = "Msg", .keys = {"message"}, .printFormat = "{}", .type = loglib::ColumnType::String}
    );
    loglib::ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    const loglib::LogTable table = loglib_test::TableFromData(std::move(data), std::move(manager));

    std::vector<std::size_t> rows = {0};
    std::vector<std::size_t> cols = {0};
    ExportRequest src{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = false,
        .includeHeaderRow = true,
    };

    loglib_test::StringExportSink sink;
    src.format = ExportFormat::Markdown;
    loglib::ExportRows(src, sink);

    const auto &out = sink.Bytes();
    REQUIRE(out.contains("a \\| b newline"));
    REQUIRE_FALSE(out.contains("a | b"));
    REQUIRE(out.starts_with("| Msg |\n| --- |"));
}

TEST_CASE("exports: RawLines echoes raw source bytes", "[exports][row_exporter]")
{
    std::vector<std::string> raws = {"line one", "line two"};
    const auto table = BuildFixtureTable(std::move(raws), 2);

    std::vector<std::size_t> rows = {0, 1};
    std::vector<std::size_t> cols;
    ExportRequest src{.table = &table, .rows = rows, .columns = cols};

    loglib_test::StringExportSink sink;
    src.format = ExportFormat::RawLines;
    loglib::ExportRows(src, sink);

    REQUIRE(sink.Bytes() == "line one\nline two\n");
}

TEST_CASE("exports: RawLines skips unavailable source rows", "[exports][row_exporter]")
{
    std::unordered_map<std::size_t, ThrowingLineSource::ThrowMode> throwSpec = {
        {2, ThrowingLineSource::ThrowMode::RuntimeError},
        {3, ThrowingLineSource::ThrowMode::LogicError},
    };
    auto source = std::make_unique<ThrowingLineSource>(std::filesystem::path("throwing.log"), std::move(throwSpec));
    auto *sourcePtr = source.get();

    loglib::KeyIndex keys;
    std::vector<loglib::LogLine> lines;
    for (std::size_t i = 0; i < 4; ++i)
    {
        loglib_test::Fields map;
        map.emplace_back("message", std::string("payload ") + std::to_string(i));
        lines.push_back(loglib_test::MakeLine(map, keys, *sourcePtr, i + 1));
    }
    loglib::LogData data(std::move(source), std::move(lines), std::move(keys));

    loglib::LogConfiguration config;
    config.columns.push_back(
        {.header = "Message", .keys = {"message"}, .printFormat = "{}", .type = loglib::ColumnType::String}
    );
    loglib::ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    const loglib::LogTable table = loglib_test::TableFromData(std::move(data), std::move(manager));

    std::vector<std::size_t> rows = {0, 1, 2, 3};
    std::vector<std::size_t> cols;
    ExportRequest src{.table = &table, .rows = rows, .columns = cols};

    loglib_test::StringExportSink sink;
    src.format = ExportFormat::RawLines;
    loglib::ExportRows(src, sink);

    REQUIRE(sink.Bytes() == "line 1\nline 4\n");
}

TEST_CASE("exports: sink write failures propagate from every format", "[exports][row_exporter]")
{
    std::vector<std::string> raws = {"first raw line", "second raw line"};
    const auto table = BuildFixtureTable(std::move(raws), 2);

    std::vector<std::size_t> rows = {0, 1};
    std::vector<std::size_t> cols = {1, 2, 3, 4, 5};
    ExportRequest src{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = false,
        .includeHeaderRow = true,
    };

    const std::array<ExportFormat, 4> formats = {
        ExportFormat::JsonLines,
        ExportFormat::Csv,
        ExportFormat::RawLines,
        ExportFormat::Markdown,
    };
    for (const ExportFormat format : formats)
    {
        // Rows are written in blocks, so a small export reaches the sink in a single call.
        ThrowOnNthWriteSink sink(/*failOnWrite=*/0);
        src.format = format;
        bool threw = false;
        try
        {
            loglib::ExportRows(src, sink);
        }
        catch (const loglib::OperationCancelled &)
        {
            FAIL("format " << loglib::FileExtension(format) << " wrongly surfaced OperationCancelled");
        }
        catch (const std::runtime_error &)
        {
            threw = true;
        }
        REQUIRE(threw);
        REQUIRE(sink.WriteCount() == std::size_t(1));
    }
}

TEST_CASE("exports: cancel mid-export leaves no partial file", "[exports][row_exporter]")
{
    constexpr std::size_t ROW_COUNT = 20000;
    std::vector<std::string> raws;
    raws.reserve(ROW_COUNT);
    for (std::size_t i = 0; i < ROW_COUNT; ++i)
    {
        raws.push_back(std::string("row ") + std::to_string(i));
    }
    const auto table = BuildFixtureTable(std::move(raws), ROW_COUNT);

    std::vector<std::size_t> rows(ROW_COUNT);
    std::iota(rows.begin(), rows.end(), 0);
    std::vector<std::size_t> cols;
    ExportRequest src{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = true,
        .includeHeaderRow = false,
    };

    const test_common::TempDir dir("exports");
    const auto destination = dir.Path() / "cancel_target.jsonl";

    loglib::StopSource stopSource;
    stopSource.RequestStop();

    {
        loglib::FileSink sink(destination);
        src.format = ExportFormat::JsonLines;
        bool threw = false;
        try
        {
            src.stopToken = stopSource.GetToken();
            loglib::ExportRows(src, sink);
        }
        catch (const loglib::OperationCancelled &)
        {
            threw = true;
        }
        REQUIRE(threw);
    }
    REQUIRE_FALSE(std::filesystem::exists(destination));
    REQUIRE_FALSE(test_common::HasTempSiblings(destination));
}

TEST_CASE(
    "exports: a long export gives the same bytes as the same rows exported in short pieces", "[exports][row_exporter]"
)
{
    constexpr std::size_t ROW_COUNT = 30000;
    constexpr std::size_t PIECE_ROWS = 1000;
    std::vector<std::string> raws(ROW_COUNT, "raw");
    const auto table = BuildFixtureTable(std::move(raws), ROW_COUNT);

    // Rows in reverse order, with a row that does not exist now and then, which the export skips.
    std::vector<std::size_t> rows;
    for (std::size_t i = 0; i < ROW_COUNT; ++i)
    {
        rows.push_back(ROW_COUNT - 1 - i);
        if (i % 997 == 0)
        {
            rows.push_back(ROW_COUNT + 7);
        }
    }
    const std::vector<std::size_t> cols = {0, 1, 2, 3, 4, 5};

    const auto exportRows = [&](ExportFormat format, std::span<const std::size_t> sourceRows) {
        ExportRequest src{
            .table = &table,
            .rows = std::vector<std::size_t>(sourceRows.begin(), sourceRows.end()),
            .columns = cols,
            .includeAllFieldsForJson = true,
            .includeHeaderRow = false,
        };
        loglib_test::StringExportSink sink;
        src.format = format;
        loglib::ExportRows(src, sink);
        return sink.Bytes();
    };

    for (const ExportFormat format : {ExportFormat::JsonLines, ExportFormat::Csv, ExportFormat::Markdown})
    {
        INFO("format " << loglib::FileExtension(format));
        std::string expected;
        for (std::size_t start = 0; start < rows.size(); start += PIECE_ROWS)
        {
            const std::size_t count = std::min(PIECE_ROWS, rows.size() - start);
            expected += exportRows(format, std::span<const std::size_t>(rows).subspan(start, count));
        }
        REQUIRE_FALSE(expected.empty());

        // The long export is cut into chunks that several threads write.
        std::vector<std::pair<std::uint64_t, std::uint64_t>> reports;
        ExportRequest src{
            .table = &table,
            .rows = rows,
            .columns = cols,
            .includeAllFieldsForJson = true,
            .includeHeaderRow = false,
        };
        loglib_test::StringExportSink sink;
        src.format = format;
        src.progress = [&](std::uint64_t done, std::uint64_t total) { reports.emplace_back(done, total); };
        loglib::ExportRows(src, sink);
        CHECK(sink.Bytes() == expected);

        REQUIRE_FALSE(reports.empty());
        CHECK(reports.back() == std::make_pair<std::uint64_t, std::uint64_t>(rows.size(), rows.size()));
        for (std::size_t i = 1; i < reports.size(); ++i)
        {
            CHECK(reports[i].first >= reports[i - 1].first);
            CHECK(reports[i].second == rows.size());
        }
    }
}

TEST_CASE(
    "exports: a stop in the middle of a long export keeps the rows written so far in order", "[exports][row_exporter]"
)
{
    constexpr std::size_t ROW_COUNT = 60000;
    std::vector<std::string> raws(ROW_COUNT, "raw");
    const auto table = BuildFixtureTable(std::move(raws), ROW_COUNT);
    std::vector<std::size_t> rows(ROW_COUNT);
    std::iota(rows.begin(), rows.end(), std::size_t{0});
    const std::vector<std::size_t> cols = {1, 3};
    ExportRequest src{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = false,
        .includeHeaderRow = false,
    };

    loglib_test::StringExportSink full;
    src.format = ExportFormat::Csv;
    loglib::ExportRows(src, full);

    // Two threads allow only a few chunks under way at once, so most chunks are still to be cut when the stop comes.
    loglib::StopSource stopSource;
    loglib_test::StringExportSink partial;
    bool cancelled = false;
    oneapi::tbb::task_arena arena(2);
    arena.execute([&] {
        try
        {
            src.format = ExportFormat::Csv;
            src.stopToken = stopSource.GetToken();
            src.progress = [&](std::uint64_t, std::uint64_t) { stopSource.RequestStop(); };
            loglib::ExportRows(src, partial);
        }
        catch (const loglib::OperationCancelled &)
        {
            cancelled = true;
        }
    });
    REQUIRE(cancelled);
    CHECK_FALSE(partial.Bytes().empty());
    CHECK(partial.Bytes().size() < full.Bytes().size());
    CHECK(full.Bytes().starts_with(partial.Bytes()));
}

TEST_CASE("exports: FileSink atomically renames the temp file on Finish", "[exports][row_exporter]")
{
    const test_common::TempDir dir("exports");
    const auto destination = dir.Path() / "atomic.txt";

    {
        loglib::FileSink sink(destination);
        REQUIRE(test_common::HasTempSiblings(destination));
        REQUIRE_FALSE(std::filesystem::exists(destination));
        sink.Write(std::string_view("hello world\n"));
        sink.Finish();
        REQUIRE(sink.Finished());
    }
    REQUIRE(std::filesystem::exists(destination));
    REQUIRE_FALSE(test_common::HasTempSiblings(destination));
    REQUIRE(test_common::ReadFile(destination) == std::string("hello world\n"));
}

TEST_CASE("exports: ExportRows rejects a format value outside the enum", "[exports]")
{
    const loglib::LogTable table;
    const loglib::ExportRequest request{.format = static_cast<ExportFormat>(99), .table = &table};
    loglib_test::StringExportSink sink;
    CHECK_THROWS_AS(loglib::ExportRows(request, sink), std::invalid_argument);
    CHECK(sink.Bytes().empty());
}

TEST_CASE("exports: FileExtension covers every format", "[exports]")
{
    REQUIRE(std::string_view(loglib::FileExtension(ExportFormat::JsonLines)) == "jsonl");
    REQUIRE(std::string_view(loglib::FileExtension(ExportFormat::Csv)) == "csv");
    REQUIRE(std::string_view(loglib::FileExtension(ExportFormat::RawLines)) == "log");
    REQUIRE(std::string_view(loglib::FileExtension(ExportFormat::Markdown)) == "md");
}

namespace
{

/** Accepts bytes until a limit and then fails, as a disk does when it fills up part way through a write. */
class FailAfterBytesSink : public loglib::ExportSink
{
public:
    explicit FailAfterBytesSink(std::size_t limit) noexcept
        : mLimit(limit)
    {
    }

    void Write(std::string_view bytes) override
    {
        if (mAccepted + bytes.size() > mLimit)
        {
            mAccepted = mLimit;
            throw std::runtime_error("simulated disk full");
        }
        mAccepted += bytes.size();
    }

    void Finish() override
    {
        mFinished = true;
    }

    [[nodiscard]] bool Finished() const noexcept
    {
        return mFinished;
    }

private:
    std::size_t mLimit;
    std::size_t mAccepted = 0;
    bool mFinished = false;
};

class CountingBytesSink : public loglib::ExportSink
{
public:
    void Write(std::string_view bytes) override
    {
        total += bytes.size();
    }

    void Finish() override
    {
    }

    std::size_t total = 0;
};

} // namespace

TEST_CASE(
    "exports: a write that fails after N bytes fails the export in every format", "[exports][row_exporter][failure]"
)
{
    std::vector<std::string> raws = {"first raw line", "second raw line", "third raw line"};
    const auto table = BuildFixtureTable(std::move(raws), 3);

    std::vector<std::size_t> rows = {0, 1, 2};
    std::vector<std::size_t> cols = {1, 2, 3, 4, 5};
    ExportRequest src{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = false,
        .includeHeaderRow = true,
    };

    for (const ExportFormat format :
         {ExportFormat::JsonLines, ExportFormat::Csv, ExportFormat::RawLines, ExportFormat::Markdown})
    {
        src.format = format;

        CountingBytesSink counting;
        loglib::ExportRows(src, counting);
        REQUIRE(counting.total > 4);

        for (const std::size_t limit : {std::size_t{0}, std::size_t{1}, counting.total / 2, counting.total - 1})
        {
            INFO("format " << loglib::FileExtension(format) << ", fails after " << limit << " of " << counting.total);
            FailAfterBytesSink sink(limit);
            CHECK_THROWS_MATCHES(
                loglib::ExportRows(src, sink),
                std::runtime_error,
                Catch::Matchers::MessageMatches(Catch::Matchers::ContainsSubstring("simulated disk full"))
            );
            CHECK_FALSE(sink.Finished());
        }

        // A limit of the full size lets the export finish.
        FailAfterBytesSink roomy(counting.total);
        CHECK_NOTHROW(loglib::ExportRows(src, roomy));
    }
}

TEST_CASE("Exporters throw IoError for a destination they cannot open", "[exports][errors][export]")
{
    const test_common::TempDir dir("documented_exceptions_export");
    const auto missingFolder = dir.Path() / "missing" / "out.json";
    CHECK_THROWS_AS(FileSink(missingFolder), IoError);
}

namespace
{

/** One row that has a and c but not b, in a table with the columns A, B and C. */
loglib::LogTable BuildSparseTable()
{
    auto stream = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("sparse.jsonl"));
    stream->AppendLine(R"({"a":"x","c":"z"})", {});
    auto *sourcePtr = stream.get();

    loglib::KeyIndex keys;
    Fields map;
    map.emplace_back("a", std::string("x"));
    map.emplace_back("c", std::string("z"));
    std::vector<loglib::LogLine> lines;
    lines.push_back(MakeLine(map, keys, *sourcePtr, 1));

    loglib::LogData data(std::move(stream), std::move(lines), std::move(keys));

    loglib::LogConfiguration config;
    for (const auto &[header, key] : {std::pair{"A", "a"}, std::pair{"B", "b"}, std::pair{"C", "c"}})
    {
        config.columns.push_back(
            {.header = header, .keys = {key}, .printFormat = "{}", .type = ColumnType::String, .parseFormats = {}}
        );
    }

    loglib::ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    return TableFromData(std::move(data), std::move(manager));
}

/** The export of the first row of the table. */
std::string ExportFormatBytes(
    const loglib::LogTable &table, ExportFormat format, std::span<const std::size_t> columns, bool includeAllJson
)
{
    const std::vector<std::size_t> rows = {0};
    const std::vector<std::size_t> cols(columns.begin(), columns.end());
    ExportRequest source{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = includeAllJson,
        .includeHeaderRow = true,
    };
    StringExportSink sink;
    source.format = format;
    loglib::ExportRows(source, sink);
    return sink.Bytes();
}

} // namespace

TEST_CASE("missing keys stay as empty CSV/Markdown cells", "[exports]")
{
    const auto table = BuildSparseTable();
    const std::vector<std::size_t> visible = VisibleColumnIndices(table.Layout());
    REQUIRE(visible == std::vector<std::size_t>{0, 1, 2});

    const std::string csv = ExportFormatBytes(table, ExportFormat::Csv, visible, false);
    REQUIRE(csv.starts_with("A,B,C\n"));
    REQUIRE(csv.contains("\nx,,z\n"));

    const std::string markdown = ExportFormatBytes(table, ExportFormat::Markdown, visible, false);
    REQUIRE(markdown.contains("| A | B | C |"));
    REQUIRE(markdown.contains("| x |  | z |"));
}

TEST_CASE("missing keys are omitted from JSON Lines", "[exports]")
{
    const auto table = BuildSparseTable();
    const std::vector<std::size_t> visible = VisibleColumnIndices(table.Layout());

    const std::string jsonAll = ExportFormatBytes(table, ExportFormat::JsonLines, visible, true);
    REQUIRE(jsonAll.contains("\"a\":\"x\""));
    REQUIRE(jsonAll.contains("\"c\":\"z\""));
    REQUIRE_FALSE(jsonAll.contains("\"b\""));

    const std::string jsonProjected = ExportFormatBytes(table, ExportFormat::JsonLines, visible, false);
    REQUIRE(jsonProjected.contains("\"a\":\"x\""));
    REQUIRE(jsonProjected.contains("\"c\":\"z\""));
    REQUIRE_FALSE(jsonProjected.contains("\"b\""));
}

TEST_CASE("JSON Lines writes only the given columns, in their order", "[exports]")
{
    const auto table = BuildSparseTable();

    const std::vector<std::size_t> onlyC = {2};
    CHECK(ExportFormatBytes(table, ExportFormat::JsonLines, onlyC, false) == "{\"c\":\"z\"}\n");

    const std::vector<std::size_t> cThenA = {2, 0};
    CHECK(ExportFormatBytes(table, ExportFormat::JsonLines, cThenA, false) == "{\"c\":\"z\",\"a\":\"x\"}\n");

    // With every field requested, the columns argument does not limit the fields.
    CHECK(ExportFormatBytes(table, ExportFormat::JsonLines, onlyC, true) == "{\"a\":\"x\",\"c\":\"z\"}\n");
}
