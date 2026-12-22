/**
 * A file load gives the same table however the work is divided: the column order, the type of every cell and the export
 * do not depend on the number of threads or on the batch size.
 */

#include <loglib_test/format_specs.hpp>
#include <loglib_test/sinks.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>

#include <loglib/core/file_line_source.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/table/log_table.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/**
 * Sixteen keys, each first seen in its own block of rows, so the order of the columns depends on which worker meets a
 * key first. The numeric key mixes 5 and 5.5 across and inside blocks, so its cell types depend on the cache of the
 * worker that parses a row. A block ends with a block of rows that hold every key.
 */
[[nodiscard]] std::string DeterminismInput()
{
    constexpr int KEY_COUNT = 16;
    constexpr int ROWS_PER_BLOCK = 400;
    std::string bytes;
    for (int block = 0; block <= KEY_COUNT; ++block)
    {
        const int keysInBlock = std::min(block + 1, KEY_COUNT);
        for (int row = 0; row < ROWS_PER_BLOCK; ++row)
        {
            bytes += "{\"id\":" + std::to_string((block * ROWS_PER_BLOCK) + row);
            bytes += (row % 3 == block % 2) ? ",\"num\":5" : ",\"num\":5.5";
            // Several keys start in the same block, in an order that differs from the order of their key text.
            for (int k = 0; k < keysInBlock; ++k)
            {
                const int key = (KEY_COUNT - 1) - k;
                bytes +=
                    ",\"key_" + std::to_string(key) + "\":\"value of the key in block " + std::to_string(block) + "\"";
            }
            bytes += "}\n";
        }
    }
    return bytes;
}

/** What a parse leaves in a table: the column order, the type of every cell, and the JSON Lines export. */
struct TableFacts
{
    std::vector<std::string> headers;
    std::vector<std::vector<std::size_t>> cellTypes;
    std::string jsonLines;
};

[[nodiscard]] TableFacts ParseIntoTable(
    const loglib::FormatSpec &format,
    const std::string &fileName,
    unsigned int threads,
    const std::string &bytes,
    std::size_t batchSizeBytes
)
{
    auto source = MemorySource(bytes, fileName);
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    ParserOptions options;
    options.threads = threads;
    options.batchSizeBytes = batchSizeBytes;
    AppendingSink sink(table);
    ParseFile(*sourcePtr, format, sink, options);

    TableFacts facts;
    const std::size_t columns = table.ColumnCount();
    for (std::size_t column = 0; column < columns; ++column)
    {
        facts.headers.push_back(table.ColumnHeader(column));
        std::vector<std::size_t> types;
        types.reserve(table.RowCount());
        for (std::size_t row = 0; row < table.RowCount(); ++row)
        {
            types.push_back(table.ValueAt(row, column).index());
        }
        facts.cellTypes.push_back(std::move(types));
    }

    std::vector<std::size_t> rows(table.RowCount());
    std::iota(rows.begin(), rows.end(), std::size_t{0});
    std::vector<std::size_t> allColumns(columns);
    std::iota(allColumns.begin(), allColumns.end(), std::size_t{0});
    ExportRequest rowSource{
        .table = &table,
        .rows = rows,
        .columns = allColumns,
        .includeAllFieldsForJson = true,
        .includeHeaderRow = false,
    };
    StringExportSink exportSink;
    rowSource.format = ExportFormat::JsonLines;
    loglib::ExportRows(rowSource, exportSink);
    facts.jsonLines = exportSink.Bytes();
    return facts;
}

} // namespace

namespace
{

constexpr int DETERMINISM_ROWS = 6800;

/** The same rows as DeterminismInput, written as logfmt. The keys of a block start in the same odd order. */
[[nodiscard]] std::string DeterminismLogfmtInput()
{
    constexpr int KEY_COUNT = 16;
    std::string bytes;
    for (int row = 0; row < DETERMINISM_ROWS; ++row)
    {
        const int block = row / 400;
        const int keysInBlock = std::min(block + 1, KEY_COUNT);
        bytes += "id=" + std::to_string(row);
        bytes += (row % 3 == block % 2) ? " num=5" : " num=5.5";
        for (int k = 0; k < keysInBlock; ++k)
        {
            bytes +=
                " key_" + std::to_string((KEY_COUNT - 1) - k) + "=\"value in block " + std::to_string(block) + "\"";
        }
        bytes += '\n';
        if (row % 97 == 0)
        {
            bytes += "  continuation of row " + std::to_string(row) + "\n";
        }
    }
    return bytes;
}

/** CSV with a fixed header, a number column that mixes 5 and 5.5, and empty cells in a column that fills up later. */
[[nodiscard]] std::string DeterminismCsvInput()
{
    std::string bytes = "id,num,msg,late\n";
    for (int row = 0; row < DETERMINISM_ROWS; ++row)
    {
        const int block = row / 400;
        bytes += std::to_string(row);
        bytes += (row % 3 == block % 2) ? ",5" : ",5.5";
        bytes += ",\"message, number " + std::to_string(row) + "\"";
        bytes += (block > 8) ? ",late value\n" : ",\n";
    }
    return bytes;
}

/** Records of a regex format with continuation lines, and a number group that mixes 5 and 5.5. */
[[nodiscard]] std::string DeterminismRegexInput()
{
    std::string bytes;
    for (int row = 0; row < DETERMINISM_ROWS; ++row)
    {
        const int block = row / 400;
        bytes += std::to_string(row);
        bytes += (row % 3 == block % 2) ? " 5 " : " 5.5 ";
        bytes += (block % 2 == 0) ? "INFO" : "WARN";
        bytes += " message " + std::to_string(row) + "\n";
        if (row % 53 == 0)
        {
            bytes += "    at frame " + std::to_string(row) + "\n";
        }
    }
    return bytes;
}

/** Parses with every thread count and batch size, five times each, and compares each result with a single thread. */
void CheckDeterministic(const loglib::FormatSpec &format, const std::string &bytes, const std::string &fileName)
{
    const TableFacts expected = ParseIntoTable(format, fileName, 1, bytes, 1024 * 1024);
    REQUIRE(expected.headers.size() >= 4);
    REQUIRE_FALSE(expected.jsonLines.empty());

    for (const unsigned int threads : {1U, 2U, 8U})
    {
        for (const std::size_t batchSize : {std::size_t{64} * 1024, std::size_t{1024} * 1024})
        {
            for (int run = 0; run < 5; ++run)
            {
                const TableFacts actual = ParseIntoTable(format, fileName, threads, bytes, batchSize);
                INFO("threads " << threads << ", batch size " << batchSize << ", run " << run);
                CHECK(actual.headers == expected.headers);
                CHECK(actual.cellTypes == expected.cellTypes);
                CHECK(actual.jsonLines == expected.jsonLines);
            }
        }
    }
}

} // namespace

TEST_CASE(
    "The same file gives the same columns, cell types and export for every thread count and batch size",
    "[load_determinism][determinism]"
)
{
    SECTION("json")
    {
        const std::string bytes = DeterminismInput();
        const TableFacts expected = ParseIntoTable(JsonSpec(), "load_determinism.jsonl", 1, bytes, 1024 * 1024);
        REQUIRE(expected.headers.size() == 18);
        // The first row of the first block decides the order of the keys it holds, and a later key follows in input
        // order.
        CHECK(expected.headers[0] == "id");
        CHECK(expected.headers[1] == "num");
        CHECK(expected.headers[2] == "key_15");
        CheckDeterministic(JsonSpec(), bytes, "load_determinism.jsonl");
    }
    SECTION("logfmt")
    {
        CheckDeterministic(LogfmtSpec(), DeterminismLogfmtInput(), "load_determinism.log");
    }
    SECTION("csv")
    {
        CheckDeterministic(CsvSpec(), DeterminismCsvInput(), "load_determinism.csv");
    }
    SECTION("regex")
    {
        const loglib::FormatSpec format = RegexSpec(
            {
                .pattern = R"(^(?<id>\d+) (?<num>\S+) (?<level>[A-Z]+) (?<msg>.*)$)",
            },
            ContinuationMode::UntilNextHeader
        );
        CheckDeterministic(format, DeterminismRegexInput(), "load_determinism_regex.log");
    }
}
