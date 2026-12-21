#include <loglib_test/common.hpp>
#include <loglib_test/parse_only.hpp>

#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>

#include <test_common/log_line_debug.hpp>

#include <catch2/catch_all.hpp>

#include <memory>
#include <string>
#include <vector>

using namespace loglib;
using namespace loglib_test;

TEST_CASE(
    "Constructor should correctly initialize LogData with a single source and provided lines and keys", "[log_data]"
)
{
    const test_common::TempDir testLogFileDir("testlogfile");
    const std::filesystem::path testLogFilePath = testLogFileDir.Write("test_file.json", "");
    auto source = IndexedFileSource(testLogFilePath);
    FileLineSource *sourcePtr = source.get();

    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    testLines.push_back(
        test_common::MakeLine(test_common::Fields{{"key1", std::string("value1")}}, testKeys, *sourcePtr, 0)
    );
    testLines.push_back(test_common::MakeLine(test_common::Fields{{"key2", int64_t{42}}}, testKeys, *sourcePtr, 0));

    LogData data(std::move(source), std::move(testLines), std::move(testKeys));

    REQUIRE(data.Sources().size() == 1);
    REQUIRE(data.Sources()[0]->Path() == testLogFilePath);
    REQUIRE(data.Sources()[0].get() == sourcePtr);

    REQUIRE(data.Lines().size() == 2);
    CHECK(std::get<std::string>(test_common::ValueByName(data.Lines()[0], data.Keys(), "key1")) == "value1");
    CHECK(std::get<int64_t>(test_common::ValueByName(data.Lines()[1], data.Keys(), "key2")) == 42);

    const auto sortedKeys = SortedKeys(data);
    REQUIRE(sortedKeys.size() == 2);
    CHECK(sortedKeys[0] == "key1");
    CHECK(sortedKeys[1] == "key2");
}
