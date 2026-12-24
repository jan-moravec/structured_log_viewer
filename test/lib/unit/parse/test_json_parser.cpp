#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/log_value_helpers.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>
#include <loglib_test/time_zones.hpp>
#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>
#include <test_common/log_record.hpp>
#include <test_common/temp_dir.hpp>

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

#include <catch2/catch_all.hpp>
#include <date/date.h>
#include <fmt/format.h>
#include <glaze/glaze.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{
constexpr uint64_t LARGE_UINT = 10000000000000000000ULL;

} // namespace

TEST_CASE("ParserOptions{} selects the default thread cap and batch size", "[json_parser]")
{
    const ParserOptions defaults;
    CHECK_FALSE(defaults.stopToken.StopRequested());
    CHECK(defaults.columns.empty());
    CHECK_FALSE(defaults.sourceTime.clock);

    CHECK(defaults.threads == 0u);
    CHECK(defaults.batchSizeBytes == 0u);
    CHECK(DEFAULT_MAX_PARSE_THREADS == 16u);
    CHECK(DEFAULT_PARSE_BATCH_BYTES == 1024u * 1024u);
}

TEST_CASE("Validate non-existent file", "[json_parser]")
{
    CHECK_FALSE(loglib::internal::LooksLikeJson(ReadProbeHead("non_existent_file.json")));
}

TEST_CASE("Validate empty file", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write("test_file.json", "");
    CHECK_FALSE(loglib::internal::LooksLikeJson(ReadProbeHead(testFilePath)));
}

TEST_CASE("Validate file with empty lines", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write("test_file.json", "\n\n\n");
    CHECK_FALSE(loglib::internal::LooksLikeJson(ReadProbeHead(testFilePath)));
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
    CHECK(loglib::internal::LooksLikeJson(ReadProbeHead(testFilePath)));
}

TEST_CASE("Validate file with invalid line", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write("test_file.json", "invalid json\n");
    CHECK_FALSE(loglib::internal::LooksLikeJson(ReadProbeHead(testFilePath)));
}

TEST_CASE("Validate file with empty JSON object", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write("test_file.json", "{}\n");
    CHECK(loglib::internal::LooksLikeJson(ReadProbeHead(testFilePath)));
}

TEST_CASE("Validate file with JSON line", "[json_parser]")
{
    const test_common::TempDir testFileDir("testfile");
    const std::filesystem::path testFilePath = testFileDir.Write(
        "test_file.json",
        R"({"key": "value"})"
        "\n"
    );
    CHECK(loglib::internal::LooksLikeJson(ReadProbeHead(testFilePath)));
}

TEST_CASE("Parse file with empty lines", "[json_parser]")
{
    // Blank lines hold nothing and are no errors, so the caller can tell an empty input from a failed parse.
    const FormatSpec format = JsonSpec();
    auto result = ParseSource(format, MemorySource("\n\n\n"));
    CHECK(result.data.Lines().empty());
    CHECK(result.errors.empty());
}

TEST_CASE("Parse file with invalid line", "[json_parser]")
{
    // Only invalid lines give no data and one error for each.
    const FormatSpec format = JsonSpec();
    auto result = ParseSource(format, MemorySource("invalid json\n"));
    CHECK(result.data.Lines().empty());
    CHECK(result.errors.size() == 1);
}

TEST_CASE("Parse file with invalid and valid line", "[json_parser]")
{
    const FormatSpec format = JsonSpec();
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
    const FormatSpec format = JsonSpec();
    auto result = ParseSource(format, MemorySource("invalid json 1\ninvalid json 2\n"));
    CHECK(result.data.Lines().empty());
    CHECK(result.errors.size() == 2);
}

/** The line number of an error counts from the start of the file, not from the start of its batch. */
TEST_CASE("Parse file with invalid lines spanning multiple pipeline batches", "[json_parser]")
{
    constexpr size_t VALID_LINES = 1000;
    constexpr size_t INVALID_LINE_NUMBER_A = 1500;
    constexpr size_t INVALID_LINE_NUMBER_B = 2500;

    // Two malformed lines at known positions, past the first batch. The text is built with append, because GCC warns
    // falsely about a chain of additions that leaves the small string buffer.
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
    const std::string testFileText = body;

    // Batches far smaller than the file, so the first bad line is in a later one.
    ParserOptions options;
    options.batchSizeBytes = 8 * 1024;
    options.threads = 1;

    auto result = ParseSource(JsonSpec(), MemorySource(testFileText), options);

    REQUIRE(result.errors.size() == 2);
    const std::string expectedA = "Error on line " + std::to_string(INVALID_LINE_NUMBER_A);
    const std::string expectedB = "Error on line " + std::to_string(INVALID_LINE_NUMBER_B);
    CHECK(FormatParseError(result.errors[0]).contains(expectedA));
    CHECK(FormatParseError(result.errors[1]).contains(expectedB));
}

TEST_CASE("Parse file with empty JSON object", "[json_parser]")
{
    const FormatSpec format = JsonSpec();

    auto result = ParseSource(format, MemorySource("{}\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    CHECK(IndexedValues(result.data.Lines()[0]).empty());
    CHECK(result.data.Keys().Size() == 0);
    REQUIRE(result.data.Sources().size() == 1);
    CHECK(result.FileSource()->Path() == "memory.log");
    CHECK(result.FileSource()->RawLine(0) == "{}");
}

TEST_CASE("Parse file with multiple empty JSON objects", "[json_parser]")
{
    const FormatSpec format = JsonSpec();

    auto result = ParseSource(format, MemorySource("{}\n{}\n"));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(result.data.Keys().Size() == 0);
    REQUIRE(result.data.Sources().size() == 1);
    CHECK(result.FileSource()->Path() == "memory.log");
    for (size_t i = 0; i < result.data.Lines().size(); i++)
    {
        CHECK(IndexedValues(result.data.Lines()[i]).empty());
        CHECK(result.FileSource()->RawLine(i) == "{}");
    }
}

TEST_CASE("Parse file with single JSON object containing single JSON element", "[json_parser]")
{
    const FormatSpec format = JsonSpec();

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
        CHECK(std::holds_alternative<std::monostate>(ValueByName(result.data.Lines()[0], result.data.Keys(), "key")));
        REQUIRE(SortedKeys(result.data).size() == 1);
        CHECK(SortedKeys(result.data)[0] == "key");
        REQUIRE(result.data.Sources().size() == 1);
        CHECK(result.FileSource()->Path() == "memory.log");
        CHECK(result.FileSource()->RawLine(0) == R"({"key":null})");
    }

    SECTION("String")
    {
        // A value may be a view into the file or an owned string.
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
            AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) == std::string_view{"value"}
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
        CHECK(std::get<uint64_t>(ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) == LARGE_UINT);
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
        CHECK(std::get<int64_t>(ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) == -12);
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
        CHECK(std::get<double>(ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) == Catch::Approx(3.14));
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
        CHECK(std::get<bool>(ValueByName(result.data.Lines()[0], result.data.Keys(), "key")) == true);
        REQUIRE(SortedKeys(result.data).size() == 1);
        CHECK(SortedKeys(result.data)[0] == "key");
        REQUIRE(result.data.Sources().size() == 1);
        CHECK(result.FileSource()->Path() == "memory.log");
        CHECK(result.FileSource()->RawLine(0) == R"({"key":true})");
    }
}

TEST_CASE("Parse file with single JSON object containing all possible JSON elements", "[json_parser]")
{
    const FormatSpec format = JsonSpec();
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

    const auto values = ToMap(result.data.Lines()[0], result.data.Keys());
    CHECK(std::holds_alternative<std::monostate>(values.at("null")));
    CHECK(AsStringView(values.at("string")) == std::string_view{"value"});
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
    const FormatSpec format = JsonSpec();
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

    const auto values = ToMap(result.data.Lines()[0], result.data.Keys());
    CHECK(std::holds_alternative<std::monostate>(values.at("1")));
    CHECK(AsStringView(values.at("2")) == std::string_view{"value"});
    CHECK(std::get<uint64_t>(values.at("3")) == LARGE_UINT);
    CHECK(std::get<int64_t>(values.at("4")) == -12);
    CHECK(std::get<double>(values.at("5")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(values.at("6")) == true);

    const auto values1 = ToMap(result.data.Lines()[1], result.data.Keys());
    CHECK(std::holds_alternative<std::monostate>(values1.at("6")));
    CHECK(AsStringView(values1.at("1")) == std::string_view{"value"});
    CHECK(std::get<uint64_t>(values1.at("2")) == LARGE_UINT);
    CHECK(std::get<int64_t>(values1.at("3")) == -12);
    CHECK(std::get<double>(values1.at("4")) == Catch::Approx(3.14));
    CHECK(std::get<bool>(values1.at("5")) == true);

    const auto values2 = ToMap(result.data.Lines()[2], result.data.Keys());
    CHECK(std::holds_alternative<std::monostate>(values2.at("5")));
    CHECK(AsStringView(values2.at("6")) == std::string_view{"value"});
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
    const FormatSpec format = JsonSpec();
    std::vector<test_common::LogRecord> records = {
        glz::generic_sorted_u64{{"key1", "value1"}}, glz::generic_sorted_u64{{"key2", "value2"}}
    };
    const std::string testFileText = SerializeRecords(records, test_common::JsonLines());

    auto result = ParseSource(format, MemorySource(testFileText));
    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == records.size());
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "key1")) == std::string_view{"value1"});
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "key2")) == std::string_view{"value2"});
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
    // The last line has no newline. Its raw line must still hold the last character.

    const FormatSpec format = JsonSpec();
    auto result = ParseSource(format, MemorySource("{\"key1\":\"value1\"}\n{\"key2\":\"value2\"}"));

    CHECK(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "key1")) == std::string_view{"value1"});
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "key2")) == std::string_view{"value2"});

    REQUIRE(result.data.Sources().size() == 1);
    const FileLineSource &file = *result.FileSource();
    REQUIRE(file.LineCount() == 2);
    CHECK(file.RawLine(0) == R"({"key1":"value1"})");
    CHECK(file.RawLine(1) == R"({"key2":"value2"})");
}

TEST_CASE("Parse file with multiple JSON objects and one invalid line", "[json_parser]")
{
    // Invalid lines are reported as errors but do not abort the parse.
    const FormatSpec format = JsonSpec();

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
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "key1")) == std::string_view{"value1"});
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "key2")) == std::string_view{"value2"});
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
    const FormatSpec format = JsonSpec();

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
    CHECK(AsStringView(ValueByName(result.data.Lines()[0], result.data.Keys(), "key1")) == std::string_view{"value1"});
    CHECK(AsStringView(ValueByName(result.data.Lines()[1], result.data.Keys(), "key2")) == std::string_view{"value2"});
    REQUIRE(result.data.Sources().size() == 1);
    REQUIRE(result.data.Lines().size() == 2);
    CHECK(result.FileSource()->Path() == "memory.log");
    CHECK(result.FileSource()->LineCount() == 4);
    CHECK(result.FileSource()->RawLine(0) == R"({"key1":"value1"})");
    CHECK(result.FileSource()->RawLine(1) == "invalid json 1");
    CHECK(result.FileSource()->RawLine(2) == R"({"key2":"value2"})");
    CHECK(result.FileSource()->RawLine(3) == "invalid json 2");
}

TEST_CASE("Parallel parse parity vs. single-thread", "[json_parser]")
{
    // The same input parsed with one thread and with all of them must give the same lines, keys and values. A string
    // and a view with the same text count as equal.
    // About 5000 lines of about 200 bytes, which is more than one batch.
    std::vector<test_common::LogRecord> records;
    records.reserve(5'000);
    // A fixed seed gives the same input every run.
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

    auto singleResult = ParseSource(JsonSpec(), MemorySource(testFileText), singleThread);
    auto multiResult = ParseSource(JsonSpec(), MemorySource(testFileText), multiThread);

    REQUIRE(singleResult.errors.empty());
    REQUIRE(multiResult.errors.empty());
    REQUIRE(singleResult.data.Lines().size() == multiResult.data.Lines().size());

    const auto singleKeys = SortedKeys(singleResult.data);
    const auto multiKeys = SortedKeys(multiResult.data);
    REQUIRE(singleKeys == multiKeys);

    // Key ids depend on the order in which the workers meet the keys, which may differ between the runs, so the rows
    // are compared by key name.
    const size_t lineCount = singleResult.data.Lines().size();
    for (size_t row = 0; row < lineCount; ++row)
    {
        const auto &lhs = singleResult.data.Lines()[row];
        const auto &rhs = multiResult.data.Lines()[row];
        for (const auto &key : singleKeys)
        {
            const auto lv = ValueByName(lhs, singleResult.data.Keys(), key);
            const auto rv = ValueByName(rhs, multiResult.data.Keys(), key);
            INFO("row=" << row << " key=" << key);
            CHECK(LogValueEquivalent(lv, rv));
        }
    }
}

TEST_CASE("WorkerKeyCache interns each key once and keeps its id stable", "[json_parser]")
{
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

TEST_CASE("Per-worker key cache survives move construction", "[json_parser]")
{
    // The state of a worker may be moved when the table of states grows. A cache that lost its entries would still give
    // right answers, only slowly, so no parse would show it.
    using namespace loglib::internal;

    const std::vector<std::string> names = {"alpha", "beta", "gamma"};
    KeyIndex keys;
    WorkerKeyCache source;
    std::vector<KeyId> ids;
    ids.reserve(names.size());
    for (const std::string &name : names)
    {
        ids.push_back(InternKeyVia(name, keys, source));
    }
    REQUIRE(source.map.size() == names.size());

    // A lookup that misses the cache inserts into the index it is given, so an empty index shows every miss.
    const auto checkCache = [&names, &ids](WorkerKeyCache &cache) {
        REQUIRE(cache.map.size() == names.size());
        KeyIndex untouched;
        for (std::size_t i = 0; i < names.size(); ++i)
        {
            CHECK(InternKeyVia(names[i], untouched, cache) == ids[i]);
        }
        CHECK(untouched.Size() == 0);
    };

    WorkerKeyCache moved(std::move(source));
    checkCache(moved);

    WorkerKeyCache assigned;
    assigned = std::move(moved);
    checkCache(assigned);
}

namespace
{

/** A time as ISO 8601 text, for the promotion test below. */
std::string FormatIsoTimestamp(std::chrono::system_clock::time_point tp)
{
    return date::format("%FT%T", date::floor<std::chrono::milliseconds>(tp));
}

} // namespace

TEST_CASE("The JSON parser turns the texts of a Time column into timestamps", "[json_parser]")
{
    // A string in a Time column comes out of the parser as a timestamp already, so no later pass is needed for it.
    InitializeTimezoneData();

    constexpr size_t LINE_COUNT = 1'000;

    // 1000 lines, 1 ms apart, each with its own time, and with other fields that differ from line to line.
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

    // A timestamp column as the application configures it: one key and one parse format.
    auto configuration = std::make_shared<LogConfiguration>();
    Column timestampColumn;
    timestampColumn.header = "timestamp";
    timestampColumn.keys = {"timestamp"};
    timestampColumn.type = ColumnType::Time;
    timestampColumn.parseFormats = {"%FT%T"};
    configuration->columns.push_back(std::move(timestampColumn));

    ParserOptions opts;
    opts.columns = configuration->columns;

    const FormatSpec format = JsonSpec();
    const ParseResult result = ParseSource(JsonSpec(), MemorySource(testFileText), opts);

    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == LINE_COUNT);

    const KeyId timestampKeyId = result.data.Keys().Find("timestamp");
    REQUIRE(timestampKeyId != INVALID_KEY_ID);

    // Every value is a timestamp. A string here would mean that the parser left it for a second pass.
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

TEST_CASE("A JSON text that is no time stays a string in a Time column and is no error", "[json_parser]")
{
    // A value that does not parse as a time stays the string that it was and is no error, so that a later pass can try
    // again.
    InitializeTimezoneData();

    const std::string testFileText = R"({"timestamp": "2024-01-01T12:00:00", "msg": "ok-1"})"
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

    const ParseResult result = ParseSource(JsonSpec(), MemorySource(testFileText), opts);

    // Only JSON errors are reported.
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

TEST_CASE("Streaming pipeline preserves absolute line numbers across runs of mid-stream empty lines", "[json_parser]")
{
    // A run of empty lines must not shift the line numbers, and each of them takes one line number and one offset.
    constexpr size_t EMPTY_LINE_COUNT = 100;

    // Five lines, 100 blank ones and five lines. Line ids count from 0, so the rows are 0 to 4 and 105 to 109, and the
    // file has 110 lines.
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

    const FormatSpec format = JsonSpec();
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

    // The raw line of every row, before and after the blank ones, is its own line of the file.
    for (size_t i = 0; i < result.data.Lines().size(); ++i)
    {
        INFO("i=" << i);
        const LogLine &line = result.data.Lines()[i];
        const std::string expectedContent = std::string(R"({"key":"value-)") + std::to_string(i + 1) + R"("})";
        CHECK(line.Source()->RawLine(line.LineId()) == expectedContent);
    }

    // The source records an offset for every line, blank ones included, so that a row opens the right line.
    const FileLineSource &file = *result.FileSource();
    CHECK(file.LineCount() == 110);

    // A blank line reads as empty and its neighbors keep their text.
    CHECK(file.RawLine(0) == R"({"key":"value-1"})");
    CHECK(file.RawLine(4) == R"({"key":"value-5"})");
    CHECK(file.RawLine(50).empty()); // somewhere in the empty run
    CHECK(file.RawLine(105) == R"({"key":"value-6"})");
    CHECK(file.RawLine(109) == R"({"key":"value-10"})");
}

TEST_CASE("ExtractFieldKey round-trips quoted, escaped, and Unicode-escape keys", "[json_parser]")
{
    // A key without a backslash is a view into the input, and one with a backslash is an owned string.
    const FormatSpec format = JsonSpec();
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

TEST_CASE("Padded-tail slow path parses lines within SIMDJSON_PADDING bytes of EOF", "[json_parser]")
{
    // A line that ends near the end of the file is copied to a padded buffer before it is parsed. Three payloads of
    // growing size make the buffer grow, and the values must be the same as on the direct path.
    const FormatSpec format = JsonSpec();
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

TEST_CASE("Fields keep their keys when the order of the fields changes between lines", "[json_parser]")
{
    // The decoder guesses each key from the field at the same position of the line before. These lines make the guess
    // wrong in every way: a swap, a missing field, an extra one, a nested object and a key that only starts the same.
    const ParseResult result = ParseSource(
        JsonSpec(),
        MemorySource(
            R"({"a":1,"b":2,"c":3})"
            "\n"
            R"({"b":20,"a":10,"c":30})"
            "\n"
            R"({"c":300})"
            "\n"
            R"({"a":1000,"x":{"b":7,"c":8},"b":2000,"c":3000})"
            "\n"
            R"({"a":1,"x":{"b":70},"bb":5,"b":2})"
            "\n"
            R"({"a":1,"x.b":71,"b":3})"
            "\n"
        )
    );
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 6);

    const std::vector<std::vector<std::pair<std::string, int64_t>>> expected = {
        {{"a", 1}, {"b", 2}, {"c", 3}},
        {{"a", 10}, {"b", 20}, {"c", 30}},
        {{"c", 300}},
        {{"a", 1000}, {"b", 2000}, {"c", 3000}, {"x.b", 7}, {"x.c", 8}},
        {{"a", 1}, {"b", 2}, {"bb", 5}, {"x.b", 70}},
        {{"a", 1}, {"b", 3}, {"x.b", 71}},
    };
    for (size_t row = 0; row < expected.size(); ++row)
    {
        CAPTURE(row);
        const LogLine &line = result.data.Lines()[row];
        CHECK(line.ValueCount() == expected[row].size());
        for (const auto &[key, value] : expected[row])
        {
            CAPTURE(key);
            CHECK(ValueByName(line, result.data.Keys(), key) == LogValue{value});
        }
    }
}

TEST_CASE("Strings with escapes keep their text when only some rows have them", "[json_parser]")
{
    // An escaped string is decoded into memory of its batch, which moves when the batch is delivered. Small batches
    // make many moves, and the rows without escapes must stay as they are.
    std::string text;
    constexpr size_t ROWS = 500;
    for (size_t row = 0; row < ROWS; ++row)
    {
        text += row % 3 == 0 ? fmt::format(R"({{"m":"tab\t{}","n":"plain"}})", row)
                             : fmt::format(R"({{"m":"slice {}","n":"plain"}})", row);
        text += '\n';
    }
    ParserOptions options;
    options.batchSizeBytes = 256;
    const ParseResult result = ParseSource(JsonSpec(), MemorySource(text), options);
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == ROWS);
    for (size_t row = 0; row < ROWS; ++row)
    {
        CAPTURE(row);
        const std::string expected = fmt::format("{}{}", row % 3 == 0 ? "tab\t" : "slice ", row);
        CHECK(AsStringView(ValueByName(result.data.Lines()[row], result.data.Keys(), "m")) == expected);
        CHECK(AsStringView(ValueByName(result.data.Lines()[row], result.data.Keys(), "n")) == "plain");
    }
}

TEST_CASE("InsertSorted preserves last-write-wins on duplicate keys above the lower_bound threshold", "[json_parser]")
{
    // With more than a few fields a key is placed by binary search instead of a linear scan. The last value must win on
    // both paths.
    // A row of 12 fields and a row of 4, each with the key dup twice. The JSON is written by hand, because a JSON
    // object model would drop the duplicate.

    const FormatSpec format = JsonSpec();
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

TEST_CASE("ParseStream with JSON emits LogLines tagged with the source", "[json_parser]")
{
    const std::string payload = R"({"k":"hello","n":1})"
                                "\n"
                                R"({"k":"world","n":2})"
                                "\n"
                                R"({"k":"three","n":3})"
                                "\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));

    CollectingSink sink;
    const FormatSpec format = JsonSpec();
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);
    CHECK_FALSE(sink.cancelled);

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

    // Every line refers to the source that was passed in, with line ids that count from 1.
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

TEST_CASE("ParseStream with JSON reports per-line errors with absolute line numbers", "[json_parser]")
{
    const std::string payload = R"({"k":"ok"})"
                                "\n"
                                "not-json\n"
                                R"({"k":"second"})"
                                "\n";

    InMemoryBytesProducer producer(payload);
    StreamLineSource source(std::filesystem::path("memory.log"));

    CollectingSink sink;
    const FormatSpec format = JsonSpec();
    ParseStream(producer, source, format, sink, ParserOptions{});

    REQUIRE(sink.finishedCalls == 1);

    size_t goodLines = 0;
    std::vector<ParseError> errors;
    for (auto &batch : sink.batches)
    {
        goodLines += batch.lines.size();
        errors.insert(errors.end(), batch.errors.begin(), batch.errors.end());
    }
    CHECK(goodLines == 2);
    REQUIRE(errors.size() == 1);
    INFO(FormatParseError(errors.front()));
    // The second line is the bad one.
    CHECK(FormatParseError(errors.front()).contains("Error on line 2:"));
}

TEST_CASE("LooksLikeJson reads a line that ends in a lot of whitespace", "[json_parser]")
{
    // Under AddressSanitizer this fails if the probe lets simdjson read past the end of its copy of the line.
    CHECK(loglib::internal::LooksLikeJson("{\"a\":1}" + std::string(100, ' ')));
    CHECK_FALSE(loglib::internal::LooksLikeJson("[1,2]" + std::string(100, '\t')));
}

TEST_CASE("Malformed JSON values fail the line instead of dropping fields", "[json_parser]")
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
    CHECK(FormatParseError(result.errors[0]).starts_with("Error on line 2:"));
    CHECK(FormatParseError(result.errors[1]).starts_with("Error on line 3:"));
    CHECK(FormatParseError(result.errors[2]).starts_with("Error on line 4:"));
}

TEST_CASE("Malformed JSON values fail the line in a live stream", "[json_parser]")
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

    CHECK(sink.RowCount() == 2);
    const auto errors = sink.Errors();
    REQUIRE(errors.size() == 6);
    CHECK(FormatParseError(errors[0]).starts_with("Error on line 2:"));
    CHECK(FormatParseError(errors[5]).starts_with("Error on line 7:"));
}

TEST_CASE("JSON integers past 64 bits keep their text", "[json_parser]")
{
    const ParseResult result = ParseText(JsonSpec(), "{\"id\":123456789012345678901234567890}\n");
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == 1);
    const LogValue value = ValueByName(result.data.Lines()[0], result.data.Keys(), "id");
    const auto text = AsStringView(value);
    REQUIRE(text.has_value());
    CHECK(*text == "123456789012345678901234567890");
}

TEST_CASE("A clean JSON file keeps its strings as slices of the file", "[json_parser]")
{
    const GeneratedLogFile file(
        "slices.jsonl", test_common::GenerateRandomLogRecords(1'000, /*seed=*/42), test_common::JsonLines()
    );
    const ParseResult result = ParsePath(JsonSpec(), file.Path());
    REQUIRE(result.errors.empty());
    REQUIRE(result.data.Lines().size() == file.RecordCount());

    std::size_t slices = 0;
    std::size_t owned = 0;
    for (const LogLine &line : result.data.Lines())
    {
        for (const CompactLogValue &value : line.CompactValues())
        {
            slices += value.tag == CompactTag::Slice ? 1U : 0U;
            owned += value.tag == CompactTag::OwnedString ? 1U : 0U;
        }
    }
    INFO("slices " << slices << ", owned strings " << owned);
    REQUIRE(slices > 0);
    CHECK(slices * 100 >= (slices + owned) * 99);
}
