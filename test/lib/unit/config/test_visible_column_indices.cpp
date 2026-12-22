

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>

#include <catch2/catch_all.hpp>

#include <string>
#include <utility>
#include <vector>

using loglib::Column;
using loglib::ColumnLayout;
using loglib::ColumnType;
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
