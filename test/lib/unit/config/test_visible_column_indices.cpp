

#include <loglib_test/table_from_data.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/log_line_debug.hpp>

#include <catch2/catch_all.hpp>

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace loglib_test;

using loglib::Column;
using loglib::ColumnLayout;
using loglib::ColumnType;
using loglib::ExportFormat;
using loglib::ExportRequest;
using loglib::LogConfiguration;
using loglib::VisibleColumnIndices;

namespace
{

Column MakeColumn(std::string header, std::string key, bool visible = true)
{
    return {
        .header = std::move(header),
        .keys = {std::move(key)},
        .printFormat = "{}",
        .type = ColumnType::String,
        .parseFormats = {},
        .visible = visible
    };
}

class MemorySink : public loglib::ExportSink
{
public:
    void Write(std::string_view bytes) override
    {
        mBuffer.append(bytes.data(), bytes.size());
    }
    void Finish() override
    {
    }
    [[nodiscard]] const std::string &Bytes() const noexcept
    {
        return mBuffer;
    }

private:
    std::string mBuffer;
};

loglib::LogTable BuildSparseTable()
{
    auto stream = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("sparse.jsonl"));
    stream->AppendLine(R"({"a":"x","c":"z"})", {});
    auto *sourcePtr = stream.get();

    loglib::KeyIndex keys;
    test_common::Fields map;
    map.emplace_back("a", std::string("x"));
    map.emplace_back("c", std::string("z"));
    std::vector<loglib::LogLine> lines;
    lines.push_back(test_common::MakeLine(map, keys, *sourcePtr, 1));

    loglib::LogData data(std::move(stream), std::move(lines), std::move(keys));

    LogConfiguration config;
    config.columns.push_back(MakeColumn("A", "a"));
    config.columns.push_back(MakeColumn("B", "b"));
    config.columns.push_back(MakeColumn("C", "c"));

    ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    return loglib_test::TableFromData(std::move(data), std::move(manager));
}

std::string ExportFormatBytes(
    const loglib::LogTable &table, ExportFormat format, std::span<const std::size_t> columns, bool includeAllJson
)
{
    std::vector<std::size_t> rows = {0};
    std::vector<std::size_t> cols(columns.begin(), columns.end());
    ExportRequest source{
        .table = &table,
        .rows = rows,
        .columns = cols,
        .includeAllFieldsForJson = includeAllJson,
        .includeHeaderRow = true,
    };
    MemorySink sink;
    source.format = format;
    loglib::ExportRows(source, sink);
    return sink.Bytes();
}

} // namespace

TEST_CASE("VisibleColumnIndices: all visible columns stay in display order", "[visible_column_indices]")
{
    LogConfiguration config;
    config.columns.push_back(MakeColumn("A", "a"));
    config.columns.push_back(MakeColumn("B", "b"));
    config.columns.push_back(MakeColumn("C", "c"));

    REQUIRE(VisibleColumnIndices(config.columns) == std::vector<std::size_t>{0, 1, 2});
}

TEST_CASE("VisibleColumnIndices: mixed hidden columns are omitted", "[visible_column_indices]")
{
    LogConfiguration config;
    config.columns.push_back(MakeColumn("A", "a", true));
    config.columns.push_back(MakeColumn("B", "b", false));
    config.columns.push_back(MakeColumn("C", "c", true));

    const std::vector<std::size_t> fromVector = VisibleColumnIndices(config.columns);
    REQUIRE(fromVector == std::vector<std::size_t>{0, 2});

    const std::vector<std::size_t> fromSpan = VisibleColumnIndices(std::span<const Column>(config.columns));
    REQUIRE(fromSpan == fromVector);
}

TEST_CASE("VisibleColumnIndices: all hidden yields no indices", "[visible_column_indices]")
{
    LogConfiguration config;
    config.columns.push_back(MakeColumn("A", "a", false));
    config.columns.push_back(MakeColumn("B", "b", false));

    REQUIRE(VisibleColumnIndices(config.columns).empty());
}

TEST_CASE("VisibleColumnIndices: reorder then project follows display order", "[visible_column_indices]")
{
    LogConfiguration config;
    config.columns.push_back(MakeColumn("A", "a", true));
    config.columns.push_back(MakeColumn("B", "b", false));
    config.columns.push_back(MakeColumn("C", "c", true));

    ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    REQUIRE(VisibleColumnIndices(manager) == std::vector<std::size_t>{0, 2});

    manager.MoveColumn(2, 0);
    REQUIRE(manager.Columns()[0].header == "C");
    REQUIRE(manager.Columns()[1].header == "A");
    REQUIRE(manager.Columns()[2].header == "B");
    REQUIRE(VisibleColumnIndices(manager) == std::vector<std::size_t>{0, 1});
}

TEST_CASE("VisibleColumnIndices: SetColumnVisible is the hide/show source", "[visible_column_indices]")
{
    LogConfiguration config;
    config.columns.push_back(MakeColumn("A", "a"));
    config.columns.push_back(MakeColumn("B", "b"));

    ColumnLayout manager;
    manager.SetColumns(std::move(config).columns);
    manager.SetColumnVisible(1, false);
    REQUIRE(VisibleColumnIndices(manager) == std::vector<std::size_t>{0});

    manager.SetColumnVisible(1, true);
    REQUIRE(VisibleColumnIndices(manager) == std::vector<std::size_t>{0, 1});
}

TEST_CASE("VisibleColumnIndices: missing keys stay as empty CSV/Markdown cells", "[visible_column_indices][exports]")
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

TEST_CASE("VisibleColumnIndices: missing keys are omitted from JSON Lines", "[visible_column_indices][exports]")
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

TEST_CASE(
    "VisibleColumnIndices: JSON Lines writes only the given columns, in their order",
    "[visible_column_indices][exports]"
)
{
    const auto table = BuildSparseTable();

    const std::vector<std::size_t> onlyC = {2};
    CHECK(ExportFormatBytes(table, ExportFormat::JsonLines, onlyC, false) == "{\"c\":\"z\"}\n");

    const std::vector<std::size_t> cThenA = {2, 0};
    CHECK(ExportFormatBytes(table, ExportFormat::JsonLines, cThenA, false) == "{\"c\":\"z\",\"a\":\"x\"}\n");

    // With every field requested, the columns argument does not limit the fields.
    CHECK(ExportFormatBytes(table, ExportFormat::JsonLines, onlyC, true) == "{\"a\":\"x\",\"c\":\"z\"}\n");
}
