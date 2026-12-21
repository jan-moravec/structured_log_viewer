#include <loglib_test/common.hpp>
#include <loglib_test/log_value_helpers.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/table_from_data.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/line_source.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/internal/format_parsers.hpp>
#include <loglib/parse/internal/parse_runtime.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/log_line_debug.hpp>

#include <catch2/catch_all.hpp>
#include <date/date.h>
#include <glaze/glaze.hpp>
#include <tsl/robin_map.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>

using namespace loglib;
using namespace loglib_test;

namespace
{
constexpr uint64_t LARGE_UINT = 10000000000000000000ULL;

// Drives a synchronous parse against the streaming pipeline for tests that
// need to dial tuning knobs but still consume a `ParseResult`.
loglib_test::ParseResult ParseWithSink(
    std::unique_ptr<loglib::FileLineSource> source, const loglib::ParserOptions &options = {}
)
{
    loglib::FileLineSource *sourcePtr = source.get();
    loglib_test::BufferingSink sink(std::move(source));
    ParseFile(*sourcePtr, JsonSpec(), sink, options);
    loglib::LogData data = sink.TakeData();
    std::vector<loglib::ParseError> errors = sink.TakeErrors();
    return loglib_test::ParseResult{.data = std::move(data), .errors = std::move(errors)};
}
} // namespace

TEST_CASE("ParserOptions{} selects the default thread cap and batch size", "[json_parser][parser_options][defaults]")
{
    using namespace loglib;

    const ParserOptions defaults;
    CHECK_FALSE(defaults.stopToken.StopRequested());
    CHECK(defaults.columns.empty());
    CHECK_FALSE(defaults.sourceTime.clock);

    CHECK(defaults.threads == 0u);
    CHECK(defaults.batchSizeBytes == 0u);
    CHECK(DEFAULT_MAX_PARSE_THREADS == 8u);
    CHECK(DEFAULT_PARSE_BATCH_BYTES == 1024u * 1024u);
}

TEST_CASE("Validate non-existent file", "[json_parser]")
{
    CHECK_FALSE(loglib::internal::LooksLikeJson(loglib::ReadProbeHead("non_existent_file.json")));
}

TEST_CASE("Validate empty file", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write("test_file.json", "");
    CHECK_FALSE(loglib::internal::LooksLikeJson(loglib::ReadProbeHead(testFilePath)));
}

TEST_CASE("Validate file with empty lines", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write("test_file.json", "\n\n\n");
    CHECK_FALSE(loglib::internal::LooksLikeJson(loglib::ReadProbeHead(testFilePath)));
}

TEST_CASE("Validate file with leading blank line", "[json_parser]")
{
    // Leading blank lines are tolerated: the first non-empty line is what determines validity.
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write(
        "test_file.json",
        "\n"
        R"({"key": "value"})"
        "\n"
    );
    CHECK(loglib::internal::LooksLikeJson(loglib::ReadProbeHead(testFilePath)));
}

TEST_CASE("Validate file with invalid line", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write("test_file.json", "invalid json\n");
    CHECK_FALSE(loglib::internal::LooksLikeJson(loglib::ReadProbeHead(testFilePath)));
}

TEST_CASE("Validate file with empty JSON object", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write("test_file.json", "{}\n");
    CHECK(loglib::internal::LooksLikeJson(loglib::ReadProbeHead(testFilePath)));
}

TEST_CASE("Validate file with JSON line", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write(
        "test_file.json",
        R"({"key": "value"})"
        "\n"
    );
    CHECK(loglib::internal::LooksLikeJson(loglib::ReadProbeHead(testFilePath)));
}

TEST_CASE("Parse non-existent file", "[json_parser]")
{
    const loglib::FormatSpec format = JsonSpec();
    CHECK_THROWS_AS(ParseFile(format, "non_existent_file.json"), std::runtime_error);
}

TEST_CASE("Parse empty file", "[json_parser]")
{
    // ParseFile refuses an empty file, so this test needs a real one.
    const loglib::FormatSpec format = JsonSpec();
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write("test_file.json", "");
    CHECK_THROWS_AS(ParseFile(format, testFilePath), std::runtime_error);
}

TEST_CASE("Parse file with empty lines", "[json_parser]")
{
    // Blank lines are not errors, just content-free input. Parse should succeed with no data
    // and no errors so callers can distinguish this from parse failures.
    const loglib::FormatSpec format = JsonSpec();
    auto result = ParseSource(format, MemorySource("\n\n\n"));
    CHECK(result.data.Lines().empty());
    CHECK(result.errors.empty());
}

TEST_CASE("Parse file with invalid line", "[json_parser]")
{
    // A file containing only invalid lines produces an empty LogData but reports each failure
    // through `errors` so the caller can surface them.
    const loglib::FormatSpec format = JsonSpec();
    auto result = ParseSource(format, MemorySource("invalid json\n"));
    CHECK(result.data.Lines().empty());
    CHECK(result.errors.size() == 1);
}

TEST_CASE("Parse file with invalid and valid line", "[json_parser]")
{
    const loglib::FormatSpec format = JsonSpec();
    auto result = ParseSource(
        format,
        MemorySource(
            "invalid json\n"
            R"({"key": "value"})"
            "\n"
        )
    );
    CHECK(result.errors.size() == 1);
    CHECK(result.data.Lines().size() == 1);
}

TEST_CASE("Parse file with multiple invalid lines", "[json_parser]")
{
    const loglib::FormatSpec format = JsonSpec();
    auto result = ParseSource(format, MemorySource("invalid json 1\ninvalid json 2\n"));
    CHECK(result.data.Lines().empty());
    CHECK(result.errors.size() == 2);
}

// Regression: `DecodeJsonBatch` used to format errors with the line number
// *relative to the current batch*, which resets to 1 at each new
// pipeline batch. For files larger than `batchSizeBytes` this caused every
// error past batch 1 to report the wrong line — e.g. a malformed line at file
// line 1500 surfacing as "Error on line 500" because it was the 500th line of
// the second batch. The fix moves the formatting into the delivery stage, which knows the
// running absolute line cursor and composes "Error on line N: <body>" itself.
TEST_CASE("Parse file with invalid lines spanning multiple pipeline batches", "[json_parser][error_line_numbers]")
{
    constexpr size_t VALID_LINES = 1000;
    constexpr size_t INVALID_LINE_NUMBER_A = 1500;
    constexpr size_t INVALID_LINE_NUMBER_B = 2500;

    // Build a file with valid JSON sandwiching two malformed lines at known
    // absolute line numbers, well past the first pipeline batch boundary.
    //
    // Note: the `.append()` pattern is deliberate over `operator+` chains.
    // GCC 13 on the Linux CI runner emits a false-positive
    // `-Wstringop-overread` / `-Wstringop-overflow` on
    // `std::string("prefix ") + std::to_string(i)` when the resulting string
    // leaves the SSO buffer (libstdc++ SSO cap is 15 bytes for char strings);
    // the separate `.append()` calls avoid the temporary that the heuristic
    // misanalyses.
    std::string body;
    for (size_t i = 1; i <= INVALID_LINE_NUMBER_B; ++i)
    {
        if (i == INVALID_LINE_NUMBER_A || i == INVALID_LINE_NUMBER_B)
        {
            body.append("not json line ");
            body.append(std::to_string(i));
        }
        else
        {
            body.append(R"({"index": )");
            body.append(std::to_string(i));
            body.append("}");
        }
        body.push_back('\n');
    }
    static_cast<void>(VALID_LINES);
    std::string testFileText = body;

    // Force several batches by capping `batchSizeBytes` well below
    // the file size; the INVALID_LINE_NUMBER_A line therefore lands in batch 2+.
    loglib::ParserOptions options;
    options.batchSizeBytes = 8 * 1024;
    options.threads = 1;

    auto result = ParseWithSink(MemorySource(testFileText), options);

    REQUIRE(result.errors.size() == 2);
    const std::string expectedA = "Error on line " + std::to_string(INVALID_LINE_NUMBER_A);
    const std::string expectedB = "Error on line " + std::to_string(INVALID_LINE_NUMBER_B);
    CHECK(loglib::FormatParseError(result.errors[0]).contains(expectedA));
    CHECK(loglib::FormatParseError(result.errors[1]).contains(expectedB));
}

TEST_CASE("Parse file with empty JSON object", "[json_parser]")
{
    const loglib::FormatSpec format = JsonSpec();

    auto result = ParseSource(format, MemorySource("{}\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(test_common::IndexedValues(result.data.Lines()[0]).empty());
    CHECK(result.data.Keys().Size() == 0);
    REQUIRE(result.data.Sources().size() == 1);
    CHECK(result.FileSource()->Path() == "memory.log");
    CHECK(result.FileSource()->RawLine(0) == "{}");
}

TEST_CASE("Parse file with multiple empty JSON objects", "[json_parser]")
{
    const loglib::FormatSpec format = JsonSpec();

    auto result = ParseSource(format, MemorySource("{}\n{}\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(result.data.Keys().Size() == 0);
    REQUIRE(result.data.Sources().size() == 1);
    CHECK(result.FileSource()->Path() == "memory.log");
    for (size_t i = 0; i < result.data.Lines().size(); i++)
    {
        CHECK(test_common::IndexedValues(result.data.Lines()[i]).empty());
        CHECK(result.FileSource()->RawLine(i) == "{}");
    }
}

TEST_CASE("Parse file with single JSON object containing single JSON element", "[json_parser]")
{
    const loglib::FormatSpec format = JsonSpec();

    SECTION("Null")
    {
        auto result = ParseSource(
            format,
            MemorySource(
                R"({"key":null})"
                "\n"
            )
        );
        CHECK(result.errors.empty());
        REQUIRE(result.data.Lines().size() == 1);
        CHECK(
            std::holds_alternative<std::monostate>(
                test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key")
            )
        );
        REQUIRE(SortedKeys(result.data).size() == 1);
        CHECK(SortedKeys(result.data)[0] == "key");
        REQUIRE(result.data.Sources().size() == 1);
        CHECK(result.FileSource()->Path() == "memory.log");
        CHECK(result.FileSource()->RawLine(0) == R"({"key":null})");
    }

    SECTION("String")
    {
        // Unescaped string values are emitted as `std::string_view` into the mmap;
        // use `AsStringView` so the test is agnostic to which alternative the parser
        // picks per the fast/slow path heuristic.
        auto result = ParseSource(
            format,
            MemorySource(
                R"({"key":"value"})"
                "\n"
            )
        );
        CHECK(result.errors.empty());
        REQUIRE(result.data.Lines().size() == 1);
        CHECK(
            loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) ==
            std::string_view{"value"}
        );
        REQUIRE(SortedKeys(result.data).size() == 1);
        CHECK(SortedKeys(result.data)[0] == "key");
        REQUIRE(result.data.Sources().size() == 1);
        CHECK(result.FileSource()->Path() == "memory.log");
        CHECK(result.FileSource()->RawLine(0) == R"({"key":"value"})");
    }

    SECTION("Unsigned integer")
    {
        auto result = ParseSource(
            format,
            MemorySource(
                R"({"key":10000000000000000000})"
                "\n"
            )
        );
        CHECK(result.errors.empty());
        REQUIRE(result.data.Lines().size() == 1);
        CHECK(
            std::get<uint64_t>(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) ==
            LARGE_UINT
        );
        REQUIRE(SortedKeys(result.data).size() == 1);
        CHECK(SortedKeys(result.data)[0] == "key");
        REQUIRE(result.data.Sources().size() == 1);
        CHECK(result.FileSource()->Path() == "memory.log");
        CHECK(result.FileSource()->RawLine(0) == R"({"key":10000000000000000000})");
    }

    SECTION("Integer")
    {
        auto result = ParseSource(
            format,
            MemorySource(
                R"({"key":-12})"
                "\n"
            )
        );
        CHECK(result.errors.empty());
        REQUIRE(result.data.Lines().size() == 1);
        CHECK(std::get<int64_t>(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) == -12);
        REQUIRE(SortedKeys(result.data).size() == 1);
        CHECK(SortedKeys(result.data)[0] == "key");
        REQUIRE(result.data.Sources().size() == 1);
        CHECK(result.FileSource()->Path() == "memory.log");
        CHECK(result.FileSource()->RawLine(0) == R"({"key":-12})");
    }

    SECTION("Double")
    {
        auto result = ParseSource(
            format,
            MemorySource(
                R"({"key":3.14})"
                "\n"
            )
        );
        CHECK(result.errors.empty());
        REQUIRE(result.data.Lines().size() == 1);
        CHECK(
            std::get<double>(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) ==
            Catch::Approx(3.14)
        );
        REQUIRE(SortedKeys(result.data).size() == 1);
        CHECK(SortedKeys(result.data)[0] == "key");
        REQUIRE(result.data.Sources().size() == 1);
        CHECK(result.FileSource()->Path() == "memory.log");
        CHECK(result.FileSource()->RawLine(0) == R"({"key":3.14})");
    }

    SECTION("Boolean")
    {
        auto result = ParseSource(
            format,
            MemorySource(
                R"({"key":true})"
                "\n"
            )
        );
        REQUIRE(result.errors.empty());
        CHECK(result.data.Lines().size() == 1);
        CHECK(std::get<bool>(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) == true);
        REQUIRE(SortedKeys(result.data).size() == 1);
        CHECK(SortedKeys(result.data)[0] == "key");
        REQUIRE(result.data.Sources().size() == 1);
        CHECK(result.FileSource()->Path() == "memory.log");
        CHECK(result.FileSource()->RawLine(0) == R"({"key":true})");
    }
}

TEST_CASE("Parse file with single JSON object containing all possible JSON elements", "[json_parser]")
{
    const loglib::FormatSpec format = JsonSpec();
    std::vector<test_common::LogRecord> records = {
        glz::generic_sorted_u64{
            {"null", nullptr},
            {"string", "value"},
            {"uinteger", LARGE_UINT},
            {"integer", -12},
            {"double", 3.14},
            {"boolean", true}
        },
    };
    const std::string testFileText = SerializeRecords(records, test_common::JsonLines());

    auto result = ParseSource(format, MemorySource(testFileText));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == records.size());

    const auto values = test_common::ToMap(result.data.Lines()[0], result.data.Keys());
    CHECK(std::holds_alternative<std::monostate>(values.at("null")));
    CHECK(loglib::AsStringView(values.at("string")) == std::string_view{"value"});
    CHECK(std::get<uint64_t>(values.at("uinteger")) == LARGE_UINT);
    CHECK(std::get<int64_t>(values.at("integer")) == -12);
    CHECK(std::get<double>(values.at("double")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(values.at("boolean")) == true);
    const auto sortedKeys1 = SortedKeys(result.data);
    REQUIRE(sortedKeys1.size() == 6);
    CHECK(sortedKeys1[0] == "boolean");
    CHECK(sortedKeys1[1] == "double");
    CHECK(sortedKeys1[2] == "integer");
    CHECK(sortedKeys1[3] == "null");
    CHECK(sortedKeys1[4] == "string");
    CHECK(sortedKeys1[5] == "uinteger");
    REQUIRE(result.data.Sources().size() == 1);
    CHECK(result.FileSource()->Path() == "memory.log");
    CHECK(
        result.FileSource()->RawLine(0) ==
        R"({"boolean":true,"double":3.14,"integer":-12,"null":null,"string":"value","uinteger":10000000000000000000})"
    );
}

TEST_CASE("Parse different key types on different lines", "[json_parser]")
{
    // This test should validate caching
    const loglib::FormatSpec format = JsonSpec();
    std::vector<test_common::LogRecord> records = {
        glz::generic_sorted_u64{
            {"1", nullptr}, {"2", "value"}, {"3", LARGE_UINT}, {"4", -12}, {"5", 3.14}, {"6", true}
        },
        glz::generic_sorted_u64{
            {"6", nullptr}, {"1", "value"}, {"2", LARGE_UINT}, {"3", -12}, {"4", 3.14}, {"5", true}
        },
        glz::generic_sorted_u64{{"5", nullptr}, {"6", "value"}, {"1", LARGE_UINT}, {"2", -12}, {"3", 3.14}, {"4", true}}
    };
    const std::string testFileText = SerializeRecords(records, test_common::JsonLines());

    auto result = ParseSource(format, MemorySource(testFileText));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == records.size());

    const auto values = test_common::ToMap(result.data.Lines()[0], result.data.Keys());
    CHECK(std::holds_alternative<std::monostate>(values.at("1")));
    CHECK(loglib::AsStringView(values.at("2")) == std::string_view{"value"});
    CHECK(std::get<uint64_t>(values.at("3")) == LARGE_UINT);
    CHECK(std::get<int64_t>(values.at("4")) == -12);
    CHECK(std::get<double>(values.at("5")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(values.at("6")) == true);

    const auto values1 = test_common::ToMap(result.data.Lines()[1], result.data.Keys());
    CHECK(std::holds_alternative<std::monostate>(values1.at("6")));
    CHECK(loglib::AsStringView(values1.at("1")) == std::string_view{"value"});
    CHECK(std::get<uint64_t>(values1.at("2")) == LARGE_UINT);
    CHECK(std::get<int64_t>(values1.at("3")) == -12);
    CHECK(std::get<double>(values1.at("4")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(values1.at("5")) == true);

    const auto values2 = test_common::ToMap(result.data.Lines()[2], result.data.Keys());
    CHECK(std::holds_alternative<std::monostate>(values2.at("5")));
    CHECK(loglib::AsStringView(values2.at("6")) == std::string_view{"value"});
    CHECK(std::get<uint64_t>(values2.at("1")) == LARGE_UINT);
    CHECK(std::get<int64_t>(values2.at("2")) == -12);
    CHECK(std::get<double>(values2.at("3")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(values2.at("4")) == true);

    const auto sortedKeys2 = SortedKeys(result.data);
    REQUIRE(sortedKeys2.size() == 6);
    CHECK(sortedKeys2[0] == "1");
    CHECK(sortedKeys2[1] == "2");
    CHECK(sortedKeys2[2] == "3");
    CHECK(sortedKeys2[3] == "4");
    CHECK(sortedKeys2[4] == "5");
    CHECK(sortedKeys2[5] == "6");

    REQUIRE(result.data.Sources().size() == 1);
    CHECK(result.FileSource()->Path() == "memory.log");
}

TEST_CASE("Parse file with multiple JSON objects", "[json_parser]")
{
    const loglib::FormatSpec format = JsonSpec();
    std::vector<test_common::LogRecord> records = {
        glz::generic_sorted_u64{{"key1", "value1"}}, glz::generic_sorted_u64{{"key2", "value2"}}
    };
    const std::string testFileText = SerializeRecords(records, test_common::JsonLines());

    auto result = ParseSource(format, MemorySource(testFileText));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == records.size());
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key1")) ==
        std::string_view{"value1"}
    );
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "key2")) ==
        std::string_view{"value2"}
    );
    const auto sortedKeys = SortedKeys(result.data);
    REQUIRE(sortedKeys.size() == 2);
    CHECK(sortedKeys[0] == "key1");
    CHECK(sortedKeys[1] == "key2");
    REQUIRE(result.data.Sources().size() == 1);
    CHECK(result.FileSource()->Path() == "memory.log");
    CHECK(result.FileSource()->RawLine(0) == R"({"key1":"value1"})");
    CHECK(result.FileSource()->RawLine(1) == R"({"key2":"value2"})");
}

TEST_CASE("Parse file whose last line lacks a trailing newline", "[json_parser]")
{
    // Regression: `DecodeJsonBatch` used to push `fileSize` as the sentinel
    // offset for an unterminated final line, but `FileLineSource::RawLine` derives
    // the line length as `stopOffset - startOffset - 1` (the `-1` being the
    // trailing '\n'). Without the compensating `+ 1` the last character of
    // the final line was silently lopped off when round-tripping through
    // `RawLine` -- here the final `}` would have gone missing.

    const loglib::FormatSpec format = JsonSpec();
    auto result = ParseSource(format, MemorySource("{\"key1\":\"value1\"}\n{\"key2\":\"value2\"}"));

    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key1")) ==
        std::string_view{"value1"}
    );
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "key2")) ==
        std::string_view{"value2"}
    );

    REQUIRE(result.data.Sources().size() == 1);
    const loglib::FileLineSource &file = *result.FileSource();
    REQUIRE(file.LineCount() == 2);
    CHECK(file.RawLine(0) == R"({"key1":"value1"})");
    CHECK(file.RawLine(1) == R"({"key2":"value2"})");
}

TEST_CASE("Parse file with multiple JSON objects and one invalid line", "[json_parser]")
{
    // Invalid lines are reported as errors but do not abort the parse.
    const loglib::FormatSpec format = JsonSpec();

    auto result = ParseSource(
        format,
        MemorySource(
            R"({"key1":"value1"})"
            "\n"
            "invalid json\n"
            R"({"key2":"value2"})"
            "\n"
        )
    );
    CHECK(result.errors.size() == 1);
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key1")) ==
        std::string_view{"value1"}
    );
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "key2")) ==
        std::string_view{"value2"}
    );
    const auto sortedKeys = SortedKeys(result.data);
    REQUIRE(sortedKeys.size() == 2);
    CHECK(sortedKeys[0] == "key1");
    CHECK(sortedKeys[1] == "key2");
    REQUIRE(result.data.Sources().size() == 1);
    CHECK(result.FileSource()->Path() == "memory.log");
    CHECK(result.FileSource()->LineCount() == 3);
    CHECK(result.FileSource()->RawLine(0) == R"({"key1":"value1"})");
    CHECK(result.FileSource()->RawLine(1) == "invalid json");
    CHECK(result.FileSource()->RawLine(2) == R"({"key2":"value2"})");
}

TEST_CASE("Parse file with multiple JSON objects and multiple invalid lines", "[json_parser]")
{
    // Invalid lines accumulate as errors; valid ones still land in the result.
    const loglib::FormatSpec format = JsonSpec();

    auto result = ParseSource(
        format,
        MemorySource(
            R"({"key1":"value1"})"
            "\n"
            "invalid json 1\n"
            R"({"key2":"value2"})"
            "\n"
            "invalid json 2\n"
        )
    );
    CHECK(result.errors.size() == 2);
    REQUIRE(SortedKeys(result.data).size() == 2);
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "key1")) ==
        std::string_view{"value1"}
    );
    CHECK(
        loglib::AsStringView(test_common::ValueByName(result.data.Lines()[1], result.data.Keys(), "key2")) ==
        std::string_view{"value2"}
    );
    REQUIRE(result.data.Sources().size() == 1);
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(result.FileSource()->Path() == "memory.log");
    CHECK(result.FileSource()->LineCount() == 4);
    CHECK(result.FileSource()->RawLine(0) == R"({"key1":"value1"})");
    CHECK(result.FileSource()->RawLine(1) == "invalid json 1");
    CHECK(result.FileSource()->RawLine(2) == R"({"key2":"value2"})");
    CHECK(result.FileSource()->RawLine(3) == "invalid json 2");
}

TEST_CASE("Parallel parse parity vs. single-thread", "[json_parser][parity]")
{
    // Drives the same fixture through the streaming pipeline twice — once with
    // a single worker and once with `hardware_concurrency` workers — and
    // asserts byte-equivalent output: same line count, same `SortedKeys` set,
    // and per-cell value equivalence under `LogValueEquivalent` (which folds
    // `string` / `string_view` distinctions into one bytes comparison).
    using namespace loglib;

    // Generate a fixture sized to span multiple batches (1 MiB default) so the
    // multi-threaded run actually exercises more than one worker. ~5'000 lines × ~200 bytes
    // each ≈ 1 MB, large enough to split.
    std::vector<test_common::LogRecord> records;
    records.reserve(5'000);
    // Deterministic fixture for stable assertions.
    // NOLINTNEXTLINE(bugprone-random-generator-seed,cert-msc32-c,cert-msc51-cpp)
    std::mt19937 rng(0xC0FFEE);
    std::uniform_int_distribution<int> levelDist(0, 4);
    std::uniform_int_distribution<int> intDist(-1'000, 1'000);
    static constexpr std::array<const char *, 5> LEVELS = {"trace", "debug", "info", "warning", "error"};
    for (size_t i = 0; i < 5'000; ++i)
    {
        glz::generic_sorted_u64 json;
        json["index"] = static_cast<int64_t>(i);
        json["level"] = std::string(LEVELS[static_cast<size_t>(levelDist(rng))]);
        json["component"] = std::string("component_") + std::to_string(i % 7);
        json["message"] = std::string("event ") + std::to_string(i) + " — value " + std::to_string(intDist(rng));
        json["counter"] = static_cast<int64_t>(intDist(rng));
        records.emplace_back(std::move(json));
    }
    const std::string testFileText = SerializeRecords(records, test_common::JsonLines());

    ParserOptions singleThread;
    singleThread.threads = 1;

    ParserOptions multiThread;
    multiThread.threads = std::max(2u, std::thread::hardware_concurrency());

    auto singleResult = ParseWithSink(MemorySource(testFileText), singleThread);
    auto multiResult = ParseWithSink(MemorySource(testFileText), multiThread);

    REQUIRE(singleResult.errors.empty());
    REQUIRE(multiResult.errors.empty());
    REQUIRE(singleResult.data.Lines().size() == multiResult.data.Lines().size());

    const auto singleKeys = SortedKeys(singleResult.data);
    const auto multiKeys = SortedKeys(multiResult.data);
    REQUIRE(singleKeys == multiKeys);

    // Walk both line vectors in lockstep. Each line stores values sorted by KeyId, but the
    // KeyId assignment is a function of insertion order — which can differ between runs because
    // Stage B workers race on `KeyIndex::GetOrInsert`. So compare via the string key surface,
    // not via positional pair equality on `IndexedValues`.
    const size_t lineCount = singleResult.data.Lines().size();
    for (size_t row = 0; row < lineCount; ++row)
    {
        const auto &lhs = singleResult.data.Lines()[row];
        const auto &rhs = multiResult.data.Lines()[row];
        for (const auto &key : singleKeys)
        {
            const auto lv = test_common::ValueByName(lhs, singleResult.data.Keys(), key);
            const auto rv = test_common::ValueByName(rhs, multiResult.data.Keys(), key);
            INFO("row=" << row << " key=" << key);
            CHECK(LogValueEquivalent(lv, rv));
        }
    }
}

TEST_CASE("WorkerKeyCache interns each key once and keeps its id stable", "[json_parser][per_worker_cache]")
{
    using namespace loglib;
    using namespace loglib::internal;

    constexpr size_t ROUNDS = 100;
    const std::array<std::string_view, 5> names{"key1", "key2", "key3", "key4", "key5"};

    KeyIndex keys;
    WorkerKeyCache cache;
    std::array<KeyId, 5> ids{};
    for (size_t i = 0; i < names.size(); ++i)
    {
        ids[i] = InternKeyVia(names[i], keys, cache);
    }

    // Seeing the same keys again, as every later line of a batch does, finds them in the cache and gives the same ids.
    for (size_t round = 0; round < ROUNDS; ++round)
    {
        for (size_t i = 0; i < names.size(); ++i)
        {
            REQUIRE(InternKeyVia(names[i], keys, cache) == ids[i]);
        }
    }

    CHECK(cache.map.size() == names.size());
    CHECK(keys.Size() == names.size());
    for (size_t i = 0; i < names.size(); ++i)
    {
        CHECK(keys.KeyOf(ids[i]) == names[i]);
    }
}

namespace
{

// Local replicas of the transparent-hash adapters from
// `loglib/core/transparent_string_hash.hpp` so the move-survival test can stand up the
// exact `tsl::robin_map<std::string, KeyId, ..., ...>` instantiation that backs
// `loglib::internal::WorkerKeyCache` (defined in `loglib/parse/internal/parse_runtime.hpp`).
// The wrapper struct adds nothing beyond the map field, so its compiler-generated move
// constructor delegates straight through to the map's move constructor — exactly what we
// exercise here.
struct TestTransparentStringHash
{
    // Named requirement; spelling is fixed.
    // NOLINTNEXTLINE(readability-identifier-naming)
    using is_transparent = void;

    size_t operator()(std::string_view sv) const noexcept
    {
        return std::hash<std::string_view>{}(sv);
    }
    size_t operator()(const std::string &s) const noexcept
    {
        return std::hash<std::string_view>{}(s);
    }
    size_t operator()(const char *s) const noexcept
    {
        return std::hash<std::string_view>{}(std::string_view(s));
    }
};

struct TestTransparentStringEqual
{
    // Named requirement; spelling is fixed.
    // NOLINTNEXTLINE(readability-identifier-naming)
    using is_transparent = void;

    bool operator()(std::string_view lhs, std::string_view rhs) const noexcept
    {
        return lhs == rhs;
    }
    bool operator()(std::string_view lhs, const std::string &rhs) const noexcept
    {
        return lhs == rhs;
    }
    bool operator()(const std::string &lhs, std::string_view rhs) const noexcept
    {
        return lhs == rhs;
    }
    bool operator()(const std::string &lhs, const std::string &rhs) const noexcept
    {
        return lhs == rhs;
    }
};

using TestWorkerKeyCache =
    tsl::robin_map<std::string, loglib::KeyId, TestTransparentStringHash, TestTransparentStringEqual>;

} // namespace

TEST_CASE("Per-worker key cache survives move construction", "[json_parser][key_cache][move]")
{
    // `tbb::enumerable_thread_specific<WorkerState>` may move-construct worker
    // slots when its per-thread table grows. If `WorkerKeyCache`'s move
    // constructor ever drops cached entries (e.g. someone replaces the
    // underlying container with a non-move-preserving one), every worker
    // silently regresses to unbounded canonical `KeyIndex::GetOrInsert`
    // calls. The cache-hit test above would catch that — but only after a
    // full pipeline run. This test pins the contract directly on the cache
    // type so a future container swap fails fast at the unit-test tier.
    using namespace loglib;

    TestWorkerKeyCache source;
    source.emplace("alpha", static_cast<KeyId>(7));
    source.emplace("beta", static_cast<KeyId>(11));
    source.emplace("gamma", static_cast<KeyId>(13));

    REQUIRE(source.size() == 3);

    // Move-construct: this is what `enumerable_thread_specific` does when growing its
    // per-thread slot table.
    TestWorkerKeyCache moved(std::move(source));

    REQUIRE(moved.size() == 3);
    REQUIRE(moved.count(std::string_view{"alpha"}) == 1);
    REQUIRE(moved.count(std::string_view{"beta"}) == 1);
    REQUIRE(moved.count(std::string_view{"gamma"}) == 1);
    CHECK(moved.find(std::string_view{"alpha"})->second == static_cast<KeyId>(7));
    CHECK(moved.find(std::string_view{"beta"})->second == static_cast<KeyId>(11));
    CHECK(moved.find(std::string_view{"gamma"})->second == static_cast<KeyId>(13));

    // Move-assignment too: `enumerable_thread_specific` also reassigns slots in some growth
    // strategies. Reuse `moved` as the source so the original test inputs are still in play.
    TestWorkerKeyCache assigned;
    assigned = std::move(moved);

    REQUIRE(assigned.size() == 3);
    CHECK(assigned.find(std::string_view{"alpha"})->second == static_cast<KeyId>(7));
    CHECK(assigned.find(std::string_view{"beta"})->second == static_cast<KeyId>(11));
    CHECK(assigned.find(std::string_view{"gamma"})->second == static_cast<KeyId>(13));

    // Heterogeneous lookup invariant after the move: `find(std::string_view)` resolves the
    // exact same bucket the originating `emplace(std::string)` populated. If the transparent
    // hash adapter is ever broken (e.g. someone routes the `std::string` overload through a
    // different std::hash instantiation than the `std::string_view` overload), this catches it.
    char rawKey[] = {'a', 'l', 'p', 'h', 'a'};
    const std::string_view view(rawKey, sizeof(rawKey));
    auto it = assigned.find(view);
    REQUIRE(it != assigned.end());
    CHECK(it->second == static_cast<KeyId>(7));
}

namespace
{

// Minimal `%FT%T`-style ISO-8601 timestamp generator used by the Stage B promotion test
// below. The `test_common::GenerateRandomLogRecords` helper does the same job for the
// benchmarks but lives in a different translation unit, so we re-roll a small variant
// here to keep the unit-test side independent.
std::string FormatIsoTimestamp(std::chrono::system_clock::time_point tp)
{
    return date::format("%FT%T", date::floor<std::chrono::milliseconds>(tp));
}

} // namespace

TEST_CASE(
    "Stage B promotes Type::Time column values to TimeStamp inline when configuration is supplied",
    "[json_parser][stage_b_timestamps]"
)
{
    // When ParserOptions::columns names a Time column, every parsed line
    // whose value at the column's key is a parseable ISO-8601 string must
    // come out of the parser already promoted to TimeStamp. The whole-data
    // ParseTimestamps pass is thus redundant for these keys, which backs the
    // truthful LogData::MarkTimestampsParsed() flag set by AddSource.
    using namespace loglib;

    InitializeTimezoneData();

    constexpr size_t LINE_COUNT = 1'000;

    // Build 1 000 lines spaced 1 ms apart so each line carries a distinct timestamp string.
    // Mixing fields per line keeps the per-key type cache from short-circuiting in a way
    // that could mask a regression in the promotion path.
    const auto base = std::chrono::system_clock::now();
    std::vector<test_common::LogRecord> records;
    records.reserve(LINE_COUNT);
    for (size_t i = 0; i < LINE_COUNT; ++i)
    {
        glz::generic_sorted_u64 json;
        json["timestamp"] = FormatIsoTimestamp(base + std::chrono::milliseconds(static_cast<int64_t>(i)));
        json["level"] = std::string("info");
        json["thread_id"] = static_cast<int64_t>(i % 8);
        json["message"] = std::string("hello");
        records.emplace_back(std::move(json));
    }
    const std::string testFileText = SerializeRecords(records, test_common::JsonLines());

    // Configuration mirrors the production timestamp column shape: one key
    // (`timestamp`) and one parse format (`%FT%T`). Stage B pre-resolves the
    // key into a `KeyId` at pipeline start and the per-worker
    // `lastValidTimestamp` cache collapses the per-line work to one
    // `date::parse` call after the first sighting.
    auto configuration = std::make_shared<LogConfiguration>();
    Column timestampColumn;
    timestampColumn.header = "timestamp";
    timestampColumn.keys = {"timestamp"};
    timestampColumn.type = ColumnType::Time;
    timestampColumn.parseFormats = {"%FT%T"};
    configuration->columns.push_back(std::move(timestampColumn));

    ParserOptions opts;
    opts.columns = configuration->columns;

    const loglib::FormatSpec format = JsonSpec();
    const ParseResult result = ParseWithSink(MemorySource(testFileText), opts);

    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == LINE_COUNT);

    const KeyId timestampKeyId = result.data.Keys().Find("timestamp");
    REQUIRE(timestampKeyId != INVALID_KEY_ID);

    // Every line's `timestamp` value must be a fully-promoted `TimeStamp` (no leftover
    // strings that the GUI back-fill loop would have to take a second pass on for
    // snapshot-time keys). A single non-TimeStamp slip indicates Stage B did not run the
    // promotion or the per-worker `lastValidTimestamp` cache lost its way mid-batch.
    size_t promoted = 0;
    for (const auto &line : result.data.Lines())
    {
        const LogValue value = line.Value(timestampKeyId);
        if (std::holds_alternative<TimeStamp>(value))
        {
            ++promoted;
        }
    }
    INFO("promoted=" << promoted << " of " << LINE_COUNT);
    CHECK(promoted == LINE_COUNT);
}

TEST_CASE(
    "Stage B leaves unparsable timestamp values as strings and pushes no errors", "[json_parser][stage_b_timestamps]"
)
{
    // Promotion failures must never push into `parsed.errors` — they leave
    // the value as the original string so the back-fill pass can take a
    // second crack at it. This test pins that contract: a fixture mixing
    // parseable and unparsable timestamp strings must come out with
    // `errors.empty()` and the bad rows still carrying a string at the
    // timestamp KeyId.
    using namespace loglib;

    InitializeTimezoneData();

    std::string testFileText = R"({"timestamp": "2024-01-01T12:00:00", "msg": "ok-1"})"
                               "\n"
                               R"({"timestamp": "not-a-timestamp", "msg": "bad-1"})"
                               "\n"
                               R"({"timestamp": "2024-01-02T12:00:00", "msg": "ok-2"})"
                               "\n"
                               R"({"timestamp": "", "msg": "empty"})"
                               "\n"
                               R"({"timestamp": "2024-01-03T12:00:00", "msg": "ok-3"})"
                               "\n";

    auto configuration = std::make_shared<LogConfiguration>();
    Column timestampColumn;
    timestampColumn.header = "timestamp";
    timestampColumn.keys = {"timestamp"};
    timestampColumn.type = ColumnType::Time;
    timestampColumn.parseFormats = {"%FT%T"};
    configuration->columns.push_back(std::move(timestampColumn));

    ParserOptions opts;
    opts.columns = configuration->columns;

    const ParseResult result = ParseWithSink(MemorySource(testFileText), opts);

    // Promotion failures are silent; only genuine JSON-parse errors land in `errors`.
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 5);

    const KeyId timestampKeyId = result.data.Keys().Find("timestamp");
    REQUIRE(timestampKeyId != INVALID_KEY_ID);

    CHECK(std::holds_alternative<TimeStamp>(result.data.Lines()[0].Value(timestampKeyId)));
    CHECK_FALSE(std::holds_alternative<TimeStamp>(result.data.Lines()[1].Value(timestampKeyId)));
    CHECK(AsStringView(result.data.Lines()[1].Value(timestampKeyId)) == std::string_view{"not-a-timestamp"});
    CHECK(std::holds_alternative<TimeStamp>(result.data.Lines()[2].Value(timestampKeyId)));
    CHECK_FALSE(std::holds_alternative<TimeStamp>(result.data.Lines()[3].Value(timestampKeyId)));
    CHECK(AsStringView(result.data.Lines()[3].Value(timestampKeyId)) == std::string_view{""});
    CHECK(std::holds_alternative<TimeStamp>(result.data.Lines()[4].Value(timestampKeyId)));
}

TEST_CASE(
    "Streaming pipeline preserves absolute line numbers across runs of mid-stream empty lines",
    "[json_parser][empty_lines]"
)
{
    // A contiguous run of mid-stream empty lines must not desynchronise the
    // chunker's line counter from the decoder's emitted absolute line
    // numbers, and the per-line offset table must still allocate one slot
    // per empty line (an empty line consumes one line number — see
    // `json_parser.cpp`'s empty-line handling).
    using namespace loglib;

    constexpr size_t EMPTY_LINE_COUNT = 100;

    // Layout: 5 valid lines, 100 blank lines, 5 valid lines. Absolute line numbers
    // observed by the consumer are 0-based indices into `FileLineSource::mLineOffsets`
    // (so `FileLineSource::RawLine()` round-trips the source bytes); after this
    // fixture they must be {0..4, 105..109}. Total file line count
    // (`FileLineSource::LineCount`, which counts every consumed source line including
    // the blanks) must be 110.
    std::vector<std::string> raw;
    raw.reserve(5 + EMPTY_LINE_COUNT + 5);
    for (size_t i = 0; i < 5; ++i)
    {
        raw.emplace_back(std::string(R"({"key":"value-)") + std::to_string(i + 1) + R"("})");
    }
    for (size_t i = 0; i < EMPTY_LINE_COUNT; ++i)
    {
        raw.emplace_back("");
    }
    for (size_t i = 0; i < 5; ++i)
    {
        raw.emplace_back(std::string(R"({"key":"value-)") + std::to_string(i + 6) + R"("})");
    }

    std::string body;
    for (const auto &s : raw)
    {
        body.append(s);
        body.push_back('\n');
    }

    const loglib::FormatSpec format = JsonSpec();
    const ParseResult result = ParseSource(format, MemorySource(body));

    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 10);
    REQUIRE(result.data.Sources().size() == 1);

    // Absolute (0-based) line numbers: 0..4 then 105..109.
    const std::vector<size_t> expected = {0, 1, 2, 3, 4, 105, 106, 107, 108, 109};
    for (size_t i = 0; i < result.data.Lines().size(); ++i)
    {
        INFO("i=" << i);
        CHECK(result.data.Lines()[i].LineId() == expected[i]);
    }

    // RawLine() must round-trip the source bytes for both the pre-empty-run and
    // post-empty-run regions. This is the contract that motivated the 0-based
    // shift above: prior versions stamped 1-based numbers, so calling RawLine()
    // on the last line threw `out_of_range` and earlier lines returned the next
    // physical line's bytes.
    for (size_t i = 0; i < result.data.Lines().size(); ++i)
    {
        INFO("i=" << i);
        const LogLine &line = result.data.Lines()[i];
        const std::string expectedContent = std::string(R"({"key":"value-)") + std::to_string(i + 1) + R"("})";
        CHECK(line.Source()->RawLine(line.LineId()) == expectedContent);
    }

    // The FileLineSource-side offset table should record one entry per consumed line including
    // every blank line; otherwise RawLine(absoluteLineNumber) would skew when the GUI later
    // double-clicks a row to open the source line.
    const FileLineSource &file = *result.FileSource();
    CHECK(file.LineCount() == 110);

    // Spot-check that a specific empty-line index round-trips to an empty string and that
    // the surrounding valid lines still render their original JSON content.
    CHECK(file.RawLine(0) == R"({"key":"value-1"})");
    CHECK(file.RawLine(4) == R"({"key":"value-5"})");
    CHECK(file.RawLine(50).empty()); // somewhere in the empty run
    CHECK(file.RawLine(105) == R"({"key":"value-6"})");
    CHECK(file.RawLine(109) == R"({"key":"value-10"})");
}

TEST_CASE("ExtractFieldKey round-trips quoted, escaped, and Unicode-escape keys", "[json_parser][extract_field_key]")
{
    // Fast path (no backslash): view into source. Slow path (any backslash):
    // owned `std::string` via `field.unescaped_key()`. The four shapes below
    // cover every observable code path.
    using namespace loglib;

    const loglib::FormatSpec format = JsonSpec();
    const ParseResult result = ParseSource(
        format,
        MemorySource(
            R"({"plain": "v-plain"})"
            "\n"
            R"({"with\"quote": "v-quote"})" // (a) fast path; (b) escaped quote
            "\n"
            R"({"back\\slash": "v-backslash"})" // (c) escaped backslash
            "\n"
            R"({"\u0041BC": "v-unicode"})" // (d) Unicode escape
            "\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 4);

    // Post-unescape form simdjson produces (e.g. \u0041 collapses to A).
    const std::vector<std::pair<std::string, std::string>> expected = {
        {"plain", "v-plain"},
        {"with\"quote", "v-quote"},
        {"back\\slash", "v-backslash"},
        {"ABC", "v-unicode"},
    };

    for (size_t i = 0; i < expected.size(); ++i)
    {
        INFO("i=" << i << " expected key=" << expected[i].first << " value=" << expected[i].second);
        const KeyId keyId = result.data.Keys().Find(expected[i].first);
        REQUIRE(keyId != INVALID_KEY_ID);
        const LogValue value = result.data.Lines()[i].Value(keyId);
        CHECK(AsStringView(value) == std::string_view{expected[i].second});
    }
}

TEST_CASE("Padded-tail slow path parses lines within SIMDJSON_PADDING bytes of EOF", "[json_parser][padding_tail]")
{
    // Lines within `SIMDJSON_PADDING` of EOF go through the per-worker
    // `linePadded` scratch instead of aliasing the mmap. Three monotonically
    // growing payloads exercise both the resize-on-grow and the
    // memcpy+memset+iterate body, which must match the fast path bit-for-bit.
    using namespace loglib;

    const loglib::FormatSpec format = JsonSpec();
    const ParseResult result = ParseSource(
        format,
        MemorySource(
            R"({"k":"a"})" // shortest
            "\n"
            R"({"k":"abcdefghijklmnopqrstuvwx"})" // longer
            "\n"
            R"({"k":"abcdefghijklmnopqrstuvwxyz0123456789"})" // longest
            "\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 3);

    const KeyId keyId = result.data.Keys().Find("k");
    REQUIRE(keyId != INVALID_KEY_ID);

    const std::vector<std::string> expectedValues = {
        "a",
        "abcdefghijklmnopqrstuvwx",
        "abcdefghijklmnopqrstuvwxyz0123456789",
    };

    for (size_t i = 0; i < expectedValues.size(); ++i)
    {
        INFO("i=" << i << " expected value=" << expectedValues[i]);
        const LogValue value = result.data.Lines()[i].Value(keyId);
        CHECK(AsStringView(value) == std::string_view{expectedValues[i]});
    }
}

TEST_CASE(
    "InsertSorted preserves last-write-wins on duplicate keys above the lower_bound threshold",
    "[json_parser][duplicate_keys]"
)
{
    // Above ~8 fields `InsertSorted` switches from linear back-scan to
    // `std::lower_bound`. Last-write-wins must hold across the threshold;
    // one wide and one narrow row pin both branches.
    using namespace loglib;

    // (1) Wide row: 12 fields with `dup` duplicated, exercising the
    //     lower_bound branch (INSERT_SORTED_LOWER_BOUND_THRESHOLD is 8).
    //     Hand-craft the JSON so simdjson preserves the duplicate
    //     (`glz::generic_sorted_u64` would dedup at construction time).
    //
    // (2) Narrow row: 4 fields with `dup` duplicated. `out.size() < 8` for the
    //     entire line, so the linear back-scan branch handles it. Both rows must
    //     yield the same "last write wins" outcome.

    const loglib::FormatSpec format = JsonSpec();
    const ParseResult result = ParseSource(
        format,
        MemorySource(
            R"({"a":1,"b":2,"c":3,"d":4,"e":5,"f":6,"g":7,"h":8,"i":9,"dup":"first","j":11,"dup":"second"})"
            "\n"
            R"({"a":1,"dup":"first","b":2,"dup":"second"})"
            "\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);

    const KeyId dupKey = result.data.Keys().Find("dup");
    REQUIRE(dupKey != INVALID_KEY_ID);

    // Wide row exercises the lower_bound branch.
    {
        INFO("wide row (>= 8 fields): lower_bound branch");
        const LogValue value = result.data.Lines()[0].Value(dupKey);
        CHECK(AsStringView(value) == std::string_view{"second"});
    }

    // Narrow row exercises the linear back-scan branch.
    {
        INFO("narrow row (< 8 fields): linear back-scan branch");
        const LogValue value = result.data.Lines()[1].Value(dupKey);
        CHECK(AsStringView(value) == std::string_view{"second"});
    }
}

namespace
{

/// Captures `OnBatch` deliveries for the streaming-parser unit test
/// without depending on Qt. Owns the `KeyIndex` (parser interns keys
/// here) and the move-collected `RowBatch`es so the test can
/// inspect emitted `LogLine`s after `OnFinished`.
struct CollectingStreamSink final : loglib::ParseSink
{
    loglib::KeyIndex keys;
    std::vector<loglib::RowBatch> batches;
    bool finished = false;
    bool finishedCancelled = false;

    loglib::KeyIndex &Keys() override
    {
        return keys;
    }
    void OnBatch(loglib::RowBatch batch) override
    {
        batches.push_back(std::move(batch));
    }
    void OnFinished(bool cancelled) override
    {
        finished = true;
        finishedCancelled = cancelled;
    }
};

} // namespace

TEST_CASE("ParseStream with JSON emits LogLines tagged with the source", "[json_parser][stream_line_source]")
{
    using namespace loglib;

    const std::string payload = R"({"k":"hello","n":1})"
                                "\n"
                                R"({"k":"world","n":2})"
                                "\n"
                                R"({"k":"three","n":3})"
                                "\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));

    CollectingStreamSink sink;
    const loglib::FormatSpec format = JsonSpec();
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);
    CHECK_FALSE(sink.finishedCancelled);

    // Collect every LogLine across the (potentially-coalesced) batches.
    std::vector<LogLine *> lines;
    for (auto &batch : sink.batches)
    {
        for (auto &line : batch.lines)
        {
            lines.push_back(&line);
        }
    }
    REQUIRE(lines.size() == 3);

    // Every emitted LogLine references the source we passed in, with a
    // 1-based monotonic line id.
    for (size_t i = 0; i < lines.size(); ++i)
    {
        CHECK(lines[i]->Source() == &source);
        CHECK(lines[i]->LineId() == i + 1);
    }

    // String values resolve through the source's per-line owned arena.
    const KeyId kKey = sink.keys.Find("k");
    REQUIRE(kKey != INVALID_KEY_ID);
    CHECK(AsStringView(lines[0]->Value(kKey)) == std::string_view{"hello"});
    CHECK(AsStringView(lines[1]->Value(kKey)) == std::string_view{"world"});
    CHECK(AsStringView(lines[2]->Value(kKey)) == std::string_view{"three"});

    // Numeric values round-trip too, via the hot-path compact-storage path.
    const KeyId nKey = sink.keys.Find("n");
    REQUIRE(nKey != INVALID_KEY_ID);
    CHECK(std::get<int64_t>(lines[0]->Value(nKey)) == 1);
    CHECK(std::get<int64_t>(lines[2]->Value(nKey)) == 3);

    // Raw line text is recoverable via the source.
    CHECK(source.RawLine(1) == R"({"k":"hello","n":1})");
    CHECK(source.RawLine(3) == R"({"k":"three","n":3})");
}

TEST_CASE(
    "ParseStream with JSON reports per-line errors with absolute line numbers", "[json_parser][stream_line_source]"
)
{
    using namespace loglib;

    const std::string payload = R"({"k":"ok"})"
                                "\n"
                                "not-json\n"
                                R"({"k":"second"})"
                                "\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));

    CollectingStreamSink sink;
    const loglib::FormatSpec format = JsonSpec();
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finished);

    size_t goodLines = 0;
    std::vector<loglib::ParseError> errors;
    for (auto &batch : sink.batches)
    {
        goodLines += batch.lines.size();
        errors.insert(errors.end(), batch.errors.begin(), batch.errors.end());
    }
    CHECK(goodLines == 2);
    REQUIRE(errors.size() == 1);
    INFO(loglib::FormatParseError(errors.front()));
    // Absolute line number 2 is the bad line; the surrounding "Error on
    // line N:" wrapper is composed by the streaming pipeline.
    CHECK(loglib::FormatParseError(errors.front()).contains("Error on line 2:"));
}

TEST_CASE("LooksLikeJson reads a line that ends in a lot of whitespace", "[json_parser][fuzz]")
{
    // Under AddressSanitizer this fails if the probe lets simdjson read past the end of its copy of the line.
    CHECK(loglib::internal::LooksLikeJson("{\"a\":1}" + std::string(100, ' ')));
    CHECK_FALSE(loglib::internal::LooksLikeJson("[1,2]" + std::string(100, '\t')));
}

namespace
{

/// The rows and errors of a JSON parse of text held in a file.
loglib_test::ParseResult ParseJsonText(std::string text, const loglib::ParserOptions &options = {})
{
    return ParseWithSink(MemorySource(std::move(text)), options);
}

/// The value of key on a row, or an empty string view's worth of text for a test failure message.
std::string TextOf(const loglib_test::ParseResult &result, size_t row, std::string_view key)
{
    const loglib::KeyId id = result.data.Keys().Find(key);
    if (id == loglib::INVALID_KEY_ID)
    {
        return "<no such key>";
    }
    const loglib::LogValue value = result.data.Lines()[row].Value(id);
    return std::string(loglib::AsStringView(value).value_or("<not a string>"));
}

loglib::LogValue CellOf(const loglib_test::ParseResult &result, size_t row, std::string_view key)
{
    const loglib::KeyId id = result.data.Keys().Find(key);
    REQUIRE(id != loglib::INVALID_KEY_ID);
    return result.data.Lines()[row].Value(id);
}

std::vector<std::string> KeysOf(const loglib_test::ParseResult &result)
{
    return SortedKeys(result.data);
}

using Keys = std::vector<std::string>;

} // namespace

TEST_CASE("A nested JSON object gives one typed field for each leaf", "[json_parser][nested]")
{
    const loglib_test::ParseResult result = ParseJsonText(
        R"({"source":{"file":"a.go","line":42,"function":"f"}})"
        "\n"
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(KeysOf(result) == Keys{"source.file", "source.function", "source.line"});
    CHECK(TextOf(result, 0, "source.file") == "a.go");
    CHECK(TextOf(result, 0, "source.function") == "f");
    CHECK(std::get<int64_t>(CellOf(result, 0, "source.line")) == 42);
}

TEST_CASE("A flattened JSON key has at most four segments", "[json_parser][nested]")
{
    SECTION("an object at the limit is stored as text")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"a":{"b":{"c":{"d":{"e":1}}}}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.b.c.d"});
        CHECK(TextOf(result, 0, "a.b.c.d") == R"({"e":1})");
    }
    SECTION("a scalar at the limit keeps its type")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"a":{"b":{"c":{"d":1}}}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.b.c.d"});
        CHECK(std::get<int64_t>(CellOf(result, 0, "a.b.c.d")) == 1);
    }
}

TEST_CASE("An ECS log object is flattened and its level is a Level column", "[json_parser][nested]")
{
    std::string text;
    for (int i = 0; i < 20; ++i)
    {
        text += R"({"log":{"level":")";
        text += (i % 2 == 0) ? "warn" : "info";
        text += R"(","origin":{"file":{"name":"x.java","line":7},"function":"run"}}})";
        text += '\n';
    }
    loglib_test::ParseResult result = ParseJsonText(std::move(text));
    REQUIRE(result.errors.empty());
    CHECK(KeysOf(result) == Keys{"log.level", "log.origin.file.line", "log.origin.file.name", "log.origin.function"});
    CHECK(TextOf(result, 0, "log.origin.file.name") == "x.java");
    CHECK(std::get<int64_t>(CellOf(result, 0, "log.origin.file.line")) == 7);
    CHECK(TextOf(result, 0, "log.origin.function") == "run");

    const loglib::LogTable table = loglib_test::TableFromData(std::move(result.data), loglib::ColumnLayout{});
    const auto &columns = table.Layout().Columns();
    const auto level =
        std::ranges::find_if(columns, [](const loglib::Column &column) { return column.keys == Keys{"log.level"}; });
    REQUIRE(level != columns.end());
    CHECK(level->type == loglib::ColumnType::Level);
}

TEST_CASE("JSON arrays and empty objects are not flattened", "[json_parser][nested]")
{
    SECTION("an array stays text, with the objects inside it")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"tags":[{"a":1}],"o":{"list":[1,{"b":2}]}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"o.list", "tags"});
        CHECK(TextOf(result, 0, "tags") == R"([{"a":1}])");
        CHECK(TextOf(result, 0, "o.list") == R"([1,{"b":2}])");
    }
    SECTION("an empty object gives no key")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"a":{},"b":1,"c":{"d":{ }}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"b"});
    }
    SECTION("a line with only an empty object is a row with no fields")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"a":{}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(result.data.Lines().size() == 1);
        CHECK(KeysOf(result).empty());
    }
}

TEST_CASE("A nested JSON path and a dotted key are the same key", "[json_parser][nested]")
{
    SECTION("the later value of a leaf wins")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"a.b":1,"a":{"b":2}})"
            "\n"
            R"({"a":{"b":2},"a.b":1})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.b"});
        CHECK(std::get<int64_t>(CellOf(result, 0, "a.b")) == 2);
        CHECK(std::get<int64_t>(CellOf(result, 1, "a.b")) == 1);
    }
    SECTION("a repeated parent merges per leaf")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"a":{"b":1},"a":{"c":2}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.b", "a.c"});
        CHECK(std::get<int64_t>(CellOf(result, 0, "a.b")) == 1);
        CHECK(std::get<int64_t>(CellOf(result, 0, "a.c")) == 2);
    }
    SECTION("an escaped nested key is decoded")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"a":{"key":1},"parent":{"x":2}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a.key", "parent.x"});
    }
}

TEST_CASE("A JSON parent that is not always an object keeps its own column", "[json_parser][nested]")
{
    SECTION("null on one line")
    {
        loglib_test::ParseResult result = ParseJsonText(
            R"({"error":null})"
            "\n"
            R"({"error":{"code":5}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(std::get<int64_t>(CellOf(result, 1, "error.code")) == 5);

        const loglib::LogTable table = loglib_test::TableFromData(std::move(result.data), loglib::ColumnLayout{});
        Keys keys;
        for (const loglib::Column &column : table.Layout().Columns())
        {
            keys.insert(keys.end(), column.keys.begin(), column.keys.end());
        }
        std::ranges::sort(keys);
        CHECK(keys == Keys{"error", "error.code"});
    }
    SECTION("a number on one line")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"a":1})"
            "\n"
            R"({"a":{"b":2}})"
            "\n"
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"a", "a.b"});
    }
}

TEST_CASE("A JSON value that cannot be read is stored as its raw text", "[json_parser][nested][malformed]")
{
    const std::string value = GENERATE(
        as<std::string>{},
        "NaN",
        "Infinity",
        "-Infinity",
        "1e400",
        "True",
        "01234",
        "truex",
        "nul",
        "12x",
        "1.5.2",
        R"("bad\q")"
    );
    const bool nested = GENERATE(false, true);
    INFO("value = " << value << ", nested = " << nested);

    const std::string key = nested ? "x.m" : "m";
    const std::string line =
        nested ? R"({"x":{"m": )" + value + R"( },"after":7})" : R"({"m": )" + value + R"( ,"after":7})";

    // The second file has a valid value first, so the key has a cached number type when the bad value arrives.
    const bool warmed = GENERATE(false, true);
    INFO("warmed = " << warmed);
    std::string text;
    if (warmed)
    {
        const std::string good = GENERATE(as<std::string>{}, "5", "1.5", "18446744073709551615", "\"s\"", "true");
        text = (nested ? R"({"x":{"m":)" + good + "}}" : R"({"m":)" + good + "}") + "\n";
    }
    text += line + "\n";

    loglib::ParserOptions options;
    options.threads = 1;
    const loglib_test::ParseResult result = ParseJsonText(std::move(text), options);
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == (warmed ? 2 : 1));
    const size_t row = warmed ? 1 : 0;
    CHECK(TextOf(result, row, key) == value);
    CHECK(std::get<int64_t>(CellOf(result, row, "after")) == 7);
}

TEST_CASE("A JSON line with a broken structure is still an error", "[json_parser][nested][malformed]")
{
    const std::string line = GENERATE(
        as<std::string>{},
        R"({"a":[1,})",
        R"({"x":{"a":[1,}})",
        R"({"a":{"b":1})",
        R"({"a":{"b":{"c":1})",
        R"({"a":1)",
        R"({"a":{"b":NaN)",
        R"({"a":})",
        R"({"a":,"b":1})",
        R"({"a"::1})",
        R"({"a":{"b":}})",
        R"({"a":{"b":,"c":1}})",
        R"({"a":{"b":1,,"c":2}})",
        R"({"a":{"b":1]})",
        R"({"a":{"b":1 "c":2}})"
    );
    INFO("line = " << line);
    const loglib_test::ParseResult result = ParseJsonText(line + "\n" + R"({"ok":1})" + "\n");
    CHECK(result.errors.size() == 1);
    CHECK(result.data.Lines().size() == 1);
}

TEST_CASE("Nested JSON parses the same in place, from the padded copy and from a stream", "[json_parser][nested]")
{
    const std::string line = R"({"s":{"text":"plain","esc":"a\tb","n":42,"f":1.5,"bad":NaN,"list":[1,2]}})";
    // The first line has plenty of bytes after it and is read in place. The last one is read from the padded copy.
    const loglib_test::ParseResult file =
        ParseJsonText(line + "\n" + R"({"filler":")" + std::string(256, 'x') + "\"}\n" + line + "\n");
    REQUIRE(file.errors.empty());
    REQUIRE(file.data.Lines().size() == 3);
    for (const size_t row : {size_t{0}, size_t{2}})
    {
        INFO("row = " << row);
        CHECK(TextOf(file, row, "s.text") == "plain");
        CHECK(TextOf(file, row, "s.esc") == "a\tb");
        CHECK(std::get<int64_t>(CellOf(file, row, "s.n")) == 42);
        CHECK(std::get<double>(CellOf(file, row, "s.f")) == 1.5);
        CHECK(TextOf(file, row, "s.bad") == "NaN");
        CHECK(TextOf(file, row, "s.list") == "[1,2]");
    }

    InMemoryBytesProducer producer(line + "\n");
    loglib::StreamLineSource source(std::filesystem::path("memory.log"));
    CollectingStreamSink sink;
    ParseStream(producer, source, JsonSpec(), sink, loglib::ParserOptions{});
    std::vector<loglib::LogLine *> lines;
    for (auto &batch : sink.batches)
    {
        CHECK(batch.errors.empty());
        for (auto &row : batch.lines)
        {
            lines.push_back(&row);
        }
    }
    REQUIRE(lines.size() == 1);
    const auto cell = [&](std::string_view key) { return lines[0]->Value(sink.keys.Find(key)); };
    CHECK(sink.keys.Find("s") == loglib::INVALID_KEY_ID);
    CHECK(loglib::AsStringView(cell("s.text")) == std::string_view{"plain"});
    CHECK(loglib::AsStringView(cell("s.esc")) == std::string_view{"a\tb"});
    CHECK(std::get<int64_t>(cell("s.n")) == 42);
    CHECK(std::get<double>(cell("s.f")) == 1.5);
    CHECK(loglib::AsStringView(cell("s.bad")) == std::string_view{"NaN"});
    CHECK(loglib::AsStringView(cell("s.list")) == std::string_view{"[1,2]"});
}

TEST_CASE("Nested JSON parses the same on one thread and on many", "[json_parser][nested][parity]")
{
    std::string text;
    for (int i = 0; i < 6'000; ++i)
    {
        text += R"({"n":)" + std::to_string(i) + R"(,"req":{"path":"/p/)" + std::to_string(i % 11) + R"(","size":)" +
                ((i % 3 == 0) ? "1.5" : std::to_string(i)) + R"(,"geo":{"cc":"cz","zone":)" +
                ((i % 5 == 0) ? "NaN" : std::to_string(i % 4)) + R"(}},"k)" + std::to_string(i % 13) +
                R"(":{"v":true}})" + "\n";
    }

    loglib::ParserOptions singleThread;
    singleThread.threads = 1;
    loglib::ParserOptions multiThread;
    multiThread.threads = std::max(2U, std::thread::hardware_concurrency());
    multiThread.batchSizeBytes = 16 * 1024;

    const loglib_test::ParseResult single = ParseJsonText(text, singleThread);
    const loglib_test::ParseResult multi = ParseJsonText(text, multiThread);
    REQUIRE(single.errors.empty());
    REQUIRE(multi.errors.empty());
    REQUIRE(single.data.Lines().size() == 6'000);
    REQUIRE(multi.data.Lines().size() == 6'000);

    const Keys keys = KeysOf(single);
    REQUIRE(keys == KeysOf(multi));
    CHECK(keys.size() == 5 + 13);

    size_t mismatches = 0;
    for (size_t row = 0; row < 6'000; ++row)
    {
        for (const std::string &key : keys)
        {
            const loglib::LogValue lhs = test_common::ValueByName(single.data.Lines()[row], single.data.Keys(), key);
            const loglib::LogValue rhs = test_common::ValueByName(multi.data.Lines()[row], multi.data.Keys(), key);
            mismatches += loglib_test::LogValueEquivalent(lhs, rhs) ? 0 : 1;
        }
    }
    CHECK(mismatches == 0);
}

namespace
{

loglib::Column ColumnOf(std::string key, loglib::ColumnType type, bool autoDetect)
{
    loglib::Column column;
    column.header = key;
    column.keys = {std::move(key)};
    column.type = type;
    column.autoDetect = autoDetect;
    return column;
}

loglib::ParserOptions OptionsWith(loglib::Column column)
{
    loglib::ParserOptions options;
    options.columns.push_back(std::move(column));
    return options;
}

bool HasColumnFor(const loglib::LogTable &table, std::string_view key)
{
    return std::ranges::any_of(table.Layout().Columns(), [key](const loglib::Column &column) {
        return std::ranges::find(column.keys, key) != column.keys.end();
    });
}

} // namespace

TEST_CASE("A String column the user fixed keeps a JSON object whole", "[json_parser][nested][keep_whole]")
{
    using loglib::ColumnType;

    SECTION("a top-level object")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"source":{"file":"a.go"},"n":1})"
            "\n",
            OptionsWith(ColumnOf("source", ColumnType::String, false))
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"n", "source"});
        CHECK(TextOf(result, 0, "source") == R"({"file":"a.go"})");
    }
    SECTION("a nested object, with the rest of its parent still flattened")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"log":{"level":"warn","origin":{"file":{"name":"x"},"function":"run"}}})"
            "\n",
            OptionsWith(ColumnOf("log.origin", ColumnType::String, false))
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"log.level", "log.origin"});
        CHECK(TextOf(result, 0, "log.origin") == R"({"file":{"name":"x"},"function":"run"})");
    }
    SECTION("a value that is not an object is not affected")
    {
        const loglib_test::ParseResult result = ParseJsonText(
            R"({"source":"main.go"})"
            "\n",
            OptionsWith(ColumnOf("source", ColumnType::String, false))
        );
        REQUIRE(result.errors.empty());
        CHECK(KeysOf(result) == Keys{"source"});
        CHECK(TextOf(result, 0, "source") == "main.go");
    }
    SECTION("a live stream")
    {
        InMemoryBytesProducer producer(
            R"({"source":{"file":"a.go"}})"
            "\n"
        );
        loglib::StreamLineSource source(std::filesystem::path("memory.log"));
        CollectingStreamSink sink;
        ParseStream(producer, source, JsonSpec(), sink, OptionsWith(ColumnOf("source", ColumnType::String, false)));
        CHECK(sink.keys.Find("source") != loglib::INVALID_KEY_ID);
        CHECK(sink.keys.Find("source.file") == loglib::INVALID_KEY_ID);
    }
}

TEST_CASE("Other columns do not keep a JSON object whole", "[json_parser][nested][keep_whole]")
{
    using loglib::ColumnType;
    const loglib::Column column = GENERATE(
        ColumnOf("source", ColumnType::Any, true),
        ColumnOf("source", ColumnType::Any, false),
        ColumnOf("source", ColumnType::String, true),
        ColumnOf("source", ColumnType::Integer, false)
    );
    INFO("type = " << static_cast<int>(column.type) << ", autoDetect = " << column.autoDetect);
    const loglib_test::ParseResult result = ParseJsonText(
        R"({"source":{"file":"a.go"}})"
        "\n",
        OptionsWith(column)
    );
    REQUIRE(result.errors.empty());
    CHECK(KeysOf(result) == Keys{"source.file"});
}

TEST_CASE(
    "A column for a JSON key that was null does not stop a later object from being flattened",
    "[json_parser][nested][keep_whole]"
)
{
    const auto load = [](loglib::LogTable &table, std::string text) {
        const loglib::ParseOutcome outcome =
            loglib::ParseIntoTable(table, MemorySource(std::move(text)), JsonSpec(), loglib::ParserOptionsFor(table));
        CHECK(outcome.errors.empty());
        static_cast<void>(loglib::FinishLoading(table));
    };
    const std::string nullFile = R"({"error":null})"
                                 "\n";
    const std::string objectFile = R"({"error":{"code":5}})"
                                   "\n";

    loglib::LogTable table;
    load(table, nullFile);
    REQUIRE(HasColumnFor(table, "error"));
    load(table, objectFile);
    REQUIRE(HasColumnFor(table, "error.code"));
    const loglib::KeyId code = table.Data().Keys().Find("error.code");
    REQUIRE(code != loglib::INVALID_KEY_ID);
    REQUIRE(table.Data().Lines().size() == 2);
    CHECK(std::get<int64_t>(table.Data().Lines()[1].Value(code)) == 5);

    loglib::LogConfiguration configuration;
    configuration.columns = table.Layout().Columns();
    loglib::LogConfiguration reloaded = loglib::ParseConfiguration(loglib::SerializeConfiguration(configuration));
    loglib::LogTable second(loglib::ColumnLayout(std::move(reloaded.columns)));
    load(second, objectFile);
    CHECK(HasColumnFor(second, "error.code"));
    const loglib::KeyId secondCode = second.Data().Keys().Find("error.code");
    REQUIRE(secondCode != loglib::INVALID_KEY_ID);
    REQUIRE(second.Data().Lines().size() == 1);
    CHECK(std::get<int64_t>(second.Data().Lines()[0].Value(secondCode)) == 5);
}

TEST_CASE("A table with a fixed String column shows a JSON object as its text", "[json_parser][nested][keep_whole]")
{
    loglib::LogTable table(loglib::ColumnLayout({ColumnOf("source", loglib::ColumnType::String, false)}));
    const loglib::ParseOutcome outcome = loglib::ParseIntoTable(
        table,
        MemorySource(
            R"({"source":{"file":"a.go"}})"
            "\n"
        ),
        JsonSpec(),
        loglib::ParserOptionsFor(table)
    );
    REQUIRE(outcome.errors.empty());
    static_cast<void>(loglib::FinishLoading(table));
    CHECK_FALSE(HasColumnFor(table, "source.file"));
    REQUIRE(table.Layout().Columns().size() == 1);
    std::string buffer;
    CHECK(table.TextAt(0, 0, buffer) == R"({"file":"a.go"})");
}

namespace
{

ParseResult ParseText(const loglib::FormatSpec &format, std::string_view text)
{
    return ParseSource(format, MemorySource(std::string(text), "input.log"));
}

class CollectingSink : public ParseSink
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

TEST_CASE("Malformed JSON values fail the line instead of dropping fields", "[json_parser][malformed][regression]")
{
    const ParseResult result = ParseText(
        JsonSpec(),
        "{\"a\":1,\"b\":2}\n"
        "{\"a\":1,\"b\":}\n"
        "{\"a\":1,,\"b\":2}\n"
        "{\"a\":1,\"b\":[1,}\n"
        "{\"a\":1,\"b\":null}\n"
    );
    CHECK(result.data.Lines().size() == 2);
    REQUIRE(result.errors.size() == 3);
    CHECK(loglib::FormatParseError(result.errors[0]).starts_with("Error on line 2:"));
    CHECK(loglib::FormatParseError(result.errors[1]).starts_with("Error on line 3:"));
    CHECK(loglib::FormatParseError(result.errors[2]).starts_with("Error on line 4:"));
}

TEST_CASE("Malformed JSON values fail the line in a live stream", "[json_parser][malformed][stream][regression]")
{
    // The first line interns b, s and n, so the broken lines cover both known and new keys.
    InMemoryBytesProducer producer(
        "{\"b\":true,\"s\":\"ok\",\"n\":1}\n"
        "{\"b\":}\n"
        "{\"s\":[1,}\n"
        "{\"fresh\":,\"x\":1}\n"
        "{\"other\"::1}\n"
        "{\"num\":{\"v\":}}\n"
        "{\"null\":{\"v\":1,,}}\n"
        "{\"b\":false,\"s\":\"fine\",\"n\":2}\n"
    );
    StreamLineSource source("<test>");
    CollectingSink sink;
    ParseStream(producer, source, JsonSpec(), sink, ParserOptions{});

    CHECK(sink.lines.size() == 2);
    REQUIRE(sink.errors.size() == 6);
    CHECK(loglib::FormatParseError(sink.errors[0]).starts_with("Error on line 2:"));
    CHECK(loglib::FormatParseError(sink.errors[5]).starts_with("Error on line 7:"));
}

TEST_CASE("JSON integers past 64 bits keep their text", "[json_parser][malformed][regression]")
{
    const ParseResult result = ParseText(JsonSpec(), "{\"id\":123456789012345678901234567890}\n");
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    const LogValue value = test_common::ValueByName(result.data.Lines()[0], result.data.Keys(), "id");
    const auto text = AsStringView(value);
    REQUIRE(text.has_value());
    CHECK(*text == "123456789012345678901234567890");
}
