#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/sources.hpp>
#include <test_common/temp_dir.hpp>

#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/internal/log_data_test_access.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>

#include <catch2/catch_all.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** Appends rows without fields whose lines are all lineBytes long, continuing after the lines appended before. */
void AppendLines(LogData &data, FileLineSource &source, size_t rows, size_t lineBytes)
{
    std::vector<LogLine> lines;
    std::vector<uint64_t> offsets;
    for (size_t row = 0; row < rows; ++row)
    {
        lines.emplace_back(std::vector<CompactLogValue>{}, source, source.LineCount() + row);
        offsets.push_back(source.EndOfLastLine() + ((row + 1) * lineBytes));
    }
    data.AppendBatch(std::move(lines), offsets);
}

} // namespace

TEST_CASE("The first batch of a file makes room for the rows of the whole file", "[log_data]")
{
    constexpr size_t LINE_BYTES = 10;
    constexpr size_t ROWS = 5000;
    LogData data;
    auto &source = dynamic_cast<FileLineSource &>(
        data.AddSource(FileLineSource::FromBytes(std::string(ROWS * LINE_BYTES, 'x'), "rows"))
    );

    AppendLines(data, source, 1000, LINE_BYTES);
    const size_t capacity = internal::LogDataTestAccess::RowCapacity(data);
    CHECK(capacity >= ROWS);
    CHECK(capacity < 2 * ROWS);

    AppendLines(data, source, ROWS - 1000, LINE_BYTES);
    CHECK(data.Lines().size() == ROWS);
    CHECK(internal::LogDataTestAccess::RowCapacity(data) == capacity);
}

TEST_CASE("A first batch of very short lines does not make room for a file full of them", "[log_data]")
{
    // Two bytes per line in the first batch would mean 50000 rows for the whole file. The file has 110.
    LogData data;
    auto &source =
        dynamic_cast<FileLineSource &>(data.AddSource(FileLineSource::FromBytes(std::string(100'000, 'x'), "rows")));
    AppendLines(data, source, 100, 2);
    CHECK(internal::LogDataTestAccess::RowCapacity(data) <= 800);

    AppendLines(data, source, 10, 9980);
    REQUIRE(data.Lines().size() == 110);
    for (size_t row = 0; row < data.Lines().size(); ++row)
    {
        CHECK(data.Lines()[row].LineId() == row);
    }
}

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
    testLines.push_back(MakeLine(Fields{{"key1", std::string("value1")}}, testKeys, *sourcePtr, 0));
    testLines.push_back(MakeLine(Fields{{"key2", int64_t{42}}}, testKeys, *sourcePtr, 0));

    LogData data(std::move(source), std::move(testLines), std::move(testKeys));

    REQUIRE(data.Sources().size() == 1);
    REQUIRE(data.Sources()[0]->Path() == testLogFilePath);
    REQUIRE(data.Sources()[0].get() == sourcePtr);

    REQUIRE(data.Lines().size() == 2);
    CHECK(std::get<std::string>(ValueByName(data.Lines()[0], data.Keys(), "key1")) == "value1");
    CHECK(std::get<int64_t>(ValueByName(data.Lines()[1], data.Keys(), "key2")) == 42);

    const auto sortedKeys = SortedKeys(data);
    REQUIRE(sortedKeys.size() == 2);
    CHECK(sortedKeys[0] == "key1");
    CHECK(sortedKeys[1] == "key2");
}
