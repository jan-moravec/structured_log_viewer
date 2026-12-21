#include <loglib_test/common.hpp>

#include <loglib/config/column.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/table/internal/timestamp_backfill.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/log_line_debug.hpp>

#include <catch2/catch_all.hpp>

#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;
using namespace loglib::internal;

namespace
{

/** @brief A fixed "now" for formats without a year, so the assumed year does not depend on the day the test runs. */
std::chrono::system_clock::time_point ReferenceNow()
{
    return std::chrono::sys_days{std::chrono::year{2025} / std::chrono::June / 15} + std::chrono::hours{12};
}

/** @brief Converts the text of every time column of logData, as the table does for a batch. */
void ConvertTimeColumns(LogData &logData, const LogConfiguration &configuration)
{
    for (const auto &column : configuration.columns)
    {
        if (column.type == ColumnType::Time)
        {
            std::vector<KeyId> keyIds;
            keyIds.reserve(column.keys.size());
            for (const std::string &key : column.keys)
            {
                keyIds.push_back(logData.Keys().Find(key));
            }
            BackfillTimestampColumn(keyIds, column, logData.Lines(), TimeZoneContext{}, ReferenceNow());
        }
    }
}

} // namespace

TEST_CASE("Converting time columns keeps the values that do not parse", "[timestamp_backfill]")
{
    const TestLogFile testLogFile;
    auto source = testLogFile.CreateFileLineSource();
    FileLineSource *sourcePtr = source.get();
    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    testLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key1", std::string("value1")}}, testKeys, *sourcePtr, 0)
    );
    testLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key1", std::string("value2")}}, testKeys, *sourcePtr, 1)
    );
    testLines.push_back(test_common::MakeLine(test_common::LogMap{{"key2", int64_t{42}}}, testKeys, *sourcePtr, 2));

    LogData logData(std::move(source), std::move(testLines), std::move(testKeys));

    // Configuration with two non-time columns initially.
    LogConfiguration configuration;
    Column column;
    column.header = "key1";
    column.keys = {"key1"};
    configuration.columns.push_back(column);
    column.header = "key2";
    column.keys = {"key2"};
    configuration.columns.push_back(column);

    configuration.columns[0].type = ColumnType::Time;
    ConvertTimeColumns(logData, configuration);

    const KeyId key1 = logData.Keys().Find("key1");
    const KeyId key2 = logData.Keys().Find("key2");
    CHECK(AsStringView(logData.Lines()[0].Value(key1)) == "value1");
    CHECK(AsStringView(logData.Lines()[1].Value(key1)) == "value2");
    CHECK(std::get<int64_t>(logData.Lines()[2].Value(key2)) == 42);
}

TEST_CASE("Converting time columns accepts different formats", "[timestamp_backfill]")
{
    const TestLogFile testLogFile;
    auto source = testLogFile.CreateFileLineSource();
    FileLineSource *sourcePtr = source.get();
    KeyIndex testKeys;
    std::vector<LogLine> testLines;
    testLines.push_back(
        test_common::MakeLine(
            test_common::LogMap{{"key", std::string("2025-04-25T12:34:56+00:00")}}, testKeys, *sourcePtr, 0
        )
    );
    testLines.push_back(
        test_common::MakeLine(
            test_common::LogMap{{"key", std::string("2025-04-25 12:34:56+00:00")}}, testKeys, *sourcePtr, 1
        )
    );
    testLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key", std::string("2025-04-25T12:34:56")}}, testKeys, *sourcePtr, 2)
    );
    testLines.push_back(
        test_common::MakeLine(test_common::LogMap{{"key", std::string("2025-04-25 12:34:56")}}, testKeys, *sourcePtr, 3)
    );

    LogData logData(std::move(source), std::move(testLines), std::move(testKeys));

    // Configuration with one Type::Time column.
    LogConfiguration configuration;
    Column column;
    column.header = "key";
    column.keys = {"key"};
    column.type = ColumnType::Time;
    column.parseFormats = {"%FT%T%Ez", "%F %T%Ez", "%FT%T", "%F %T"};
    configuration.columns.push_back(column);

    ConvertTimeColumns(logData, configuration);

    REQUIRE(logData.Lines().size() == 4);

    const TimeStamp timestamp{std::chrono::microseconds{1745584496000000}};

    CHECK(std::get<TimeStamp>(test_common::ValueByName(logData.Lines()[0], logData.Keys(), "key")) == timestamp);
    CHECK(std::get<TimeStamp>(test_common::ValueByName(logData.Lines()[1], logData.Keys(), "key")) == timestamp);
    CHECK(std::get<TimeStamp>(test_common::ValueByName(logData.Lines()[2], logData.Keys(), "key")) == timestamp);
    CHECK(std::get<TimeStamp>(test_common::ValueByName(logData.Lines()[3], logData.Keys(), "key")) == timestamp);
}
