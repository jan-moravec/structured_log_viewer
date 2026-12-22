
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/internal/log_configuration_glaze_meta.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>
#include <glaze/glaze.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

using namespace loglib;
using namespace loglib_test;
using namespace loglib::internal;

namespace
{

/** The top-level leaves of an expression: its own leaf, or the leaf children of an AND. Empty for the default one. */
[[nodiscard]] std::vector<FilterCondition> LegacyLeavesOf(const FilterExpression &expression)
{
    std::vector<FilterCondition> out;
    if (const auto *leaf = std::get_if<FilterExpression::Leaf>(&expression.node); leaf != nullptr)
    {
        out.push_back(leaf->condition);
        return out;
    }
    if (const auto *asAnd = std::get_if<FilterExpression::And>(&expression.node); asAnd != nullptr)
    {
        for (const auto &child : asAnd->children)
        {
            if (const auto *childLeaf = std::get_if<FilterExpression::Leaf>(&child.node); childLeaf != nullptr)
            {
                out.push_back(childLeaf->condition);
            }
        }
    }
    return out;
}

/** An AND of one leaf for each condition. */
[[nodiscard]] FilterExpression LeavesAsExpression(std::vector<FilterCondition> leaves)
{
    FilterExpression::And node;
    node.children.reserve(leaves.size());
    for (auto &rule : leaves)
    {
        FilterExpression child;
        child.node = FilterExpression::Leaf{std::move(rule)};
        node.children.push_back(std::move(child));
    }
    FilterExpression expression;
    expression.node = std::move(node);
    return expression;
}

/** The first column whose keys are all among the given keys, or -1. It does not use the library's own lookup. */
[[nodiscard]] int LegacyColumnKeysToRow(const std::vector<std::string> &keys, const std::vector<Column> &columns)
{
    if (keys.empty())
    {
        return -1;
    }
    for (size_t i = 0; i < columns.size(); ++i)
    {
        const auto &columnKeys = columns[i].keys;
        bool ok = true;
        for (const auto &k : keys)
        {
            if (std::ranges::find(columnKeys, k) == columnKeys.end())
            {
                ok = false;
                break;
            }
        }
        if (ok)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

} // namespace

TEST_CASE("AppendKeys with no keys should not modify configuration", "[column_layout]")
{
    LogConfiguration logConfiguration;
    const Column defaultColumn = {
        .header = "test",
        .keys = {"test"},
        .printFormat = "{}",
        .type = ColumnType::Any,
        .parseFormats = {},
    };
    logConfiguration.columns.push_back(defaultColumn);
    ColumnLayout manager(logConfiguration.columns);

    const size_t initialColumnCount = manager.Columns().size();

    manager.AppendKeys({});

    CHECK(manager.Columns().size() == initialColumnCount);
    CHECK(manager.Columns()[0].header == defaultColumn.header);
    CHECK(manager.Columns()[0].keys == defaultColumn.keys);
    CHECK(manager.Columns()[0].parseFormats == defaultColumn.parseFormats);
    CHECK(manager.Columns()[0].printFormat == defaultColumn.printFormat);
    CHECK(manager.Columns()[0].type == defaultColumn.type);
}

TEST_CASE("AppendKeys recognises common timestamp aliases as Type::Time and ignores bare 't'", "[column_layout]")
{
    // A bare t is not taken for a time key. The well-known names are.
    ColumnLayout manager;
    manager.AppendKeys({"timestamp", "time", "ts", "@timestamp", "datetime", "created_at", "t", "tag"});

    const auto &columns = manager.Columns();
    REQUIRE(columns.size() == 8);

    auto findColumn = [&columns](std::string_view header) {
        return std::ranges::find_if(columns, [header](const auto &c) { return c.header == header; });
    };

    const auto checkType = [&](std::string_view header, ColumnType expected) {
        const auto it = findColumn(header);
        REQUIRE(it != columns.end());
        CHECK(it->type == expected);
    };

    checkType("timestamp", ColumnType::Time);
    checkType("time", ColumnType::Time);
    checkType("ts", ColumnType::Time);
    checkType("@timestamp", ColumnType::Time);
    checkType("datetime", ColumnType::Time);
    checkType("created_at", ColumnType::Time);

    checkType("t", ColumnType::Any);
    checkType("tag", ColumnType::Any);
}

TEST_CASE("AppendKeys with mixed keys seeds the timestamp column", "[column_layout]")
{
    LogConfiguration logConfiguration;
    logConfiguration.columns.push_back(
        {.header = "regular", .keys = {"regular"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout manager(logConfiguration.columns);

    manager.AppendKeys({"regular", "newKey", "timestamp"});

    REQUIRE(manager.Columns().size() == 3);

    CHECK(manager.Columns()[0].header == "regular");
    CHECK(manager.Columns()[1].header == "newKey");
    CHECK(manager.Columns()[2].header == "timestamp");
    CHECK(manager.Columns()[2].type == ColumnType::Time);

    CHECK(manager.Columns()[2].printFormat == "%F %H:%M:%S");
    // ISO 8601 comes first, so a common timestamp is parsed by the fast path.
    const auto &seeded = manager.Columns()[2].parseFormats;
    REQUIRE(seeded == DefaultTimeParseFormats());
    CHECK(seeded.front() == "%FT%T%Ez");
    CHECK(std::ranges::find(seeded, std::string("%d/%b/%Y:%H:%M:%S %z")) != seeded.end());
}

/** Every call that changes the columns has to drop the cache of the keys they hold. */

TEST_CASE("AppendKeys after a key query sees the new key", "[column_layout]")
{
    ColumnLayout manager;

    manager.AppendKeys({"alpha"});
    REQUIRE(manager.Columns().size() == 1);
    CHECK(manager.Columns()[0].header == "alpha");

    // Duplicate "alpha" inside the call must not double-add.
    manager.AppendKeys({"alpha", "beta", "alpha"});
    REQUIRE(manager.Columns().size() == 2);
    CHECK(manager.Columns()[0].header == "alpha");
    CHECK(manager.Columns()[1].header == "beta");
}

TEST_CASE("A second AppendKeys still makes a timestamp key a time column", "[column_layout]")
{
    ColumnLayout manager;

    manager.AppendKeys({"regular"});
    REQUIRE(manager.Columns().size() == 1);

    // The second call must skip "regular" and add "timestamp" as Type::Time.
    manager.AppendKeys({"regular", "timestamp"});

    REQUIRE(manager.Columns().size() == 2);
    CHECK(manager.Columns()[0].header == "regular");
    CHECK(manager.Columns()[1].header == "timestamp");
    CHECK(manager.Columns()[1].type == ColumnType::Time);
}

TEST_CASE("AppendKeys skips the keys that columns already hold", "[column_layout]")
{
    // Both keys are in a column already.
    LogConfiguration logConfiguration;
    logConfiguration.columns.push_back(
        {.header = "regular", .keys = {"regular"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout manager(logConfiguration.columns);

    manager.AppendKeys({"regular", "newKey", "timestamp"});

    // New keys go to the end in the order they are given.
    REQUIRE(manager.Columns().size() == 3);
    CHECK(manager.Columns()[0].header == "regular");
    CHECK(manager.Columns()[1].header == "newKey");
    CHECK(manager.Columns()[2].header == "timestamp");
}

TEST_CASE("A column whose keys differ from its header is matched by key", "[column_layout]")
{
    // AppendKeys looks at the keys of the columns, not at their headers.
    LogConfiguration logConfiguration;
    logConfiguration.columns.push_back({
        .header = "display",
        .keys = {"raw_key", "alias"},
        .printFormat = "{}",
        .type = ColumnType::Any,
        .parseFormats = {},
    });
    ColumnLayout manager(logConfiguration.columns);

    manager.AppendKeys({"display", "raw_key", "alias", "fresh"});

    // Only "display" and "fresh" are added ("raw_key"/"alias" hit the cache).
    REQUIRE(manager.Columns().size() == 3);
    CHECK(manager.Columns()[0].header == "display");
    CHECK(manager.Columns()[1].header == "display"); // header reused; keys differ
    CHECK(manager.Columns()[2].header == "fresh");
    CHECK(manager.Columns()[1].keys == std::vector<std::string>{"display"});
    CHECK(manager.Columns()[2].keys == std::vector<std::string>{"fresh"});
}

TEST_CASE(
    "Newly-discovered keys default to Type::Any with autoDetect=true so the auto-detector scans them", "[column_layout]"
)
{
    // A new key starts as a candidate for type detection.

    SECTION("AppendKeys assigns the candidate state to fresh keys")
    {
        ColumnLayout manager;
        manager.AppendKeys({"level"});
        REQUIRE(manager.Columns().size() == 1);
        CHECK(manager.Columns()[0].type == ColumnType::Any);
        CHECK(manager.Columns()[0].autoDetect);
    }

    SECTION("AppendKeys assigns the candidate state to every freshly-added non-time key")
    {
        ColumnLayout manager;
        manager.AppendKeys({"k1", "k2"});

        REQUIRE(manager.Columns().size() == 2);
        for (const auto &column : manager.Columns())
        {
            CHECK(column.type == ColumnType::Any);
            CHECK(column.autoDetect);
        }
    }
}

TEST_CASE("ColumnLayout::SetColumnHeader renames the display label without touching keys", "[column_layout]")
{
    // The header is what the user sees. The keys bind the column to the data, so a rename leaves them alone.
    ColumnLayout manager;
    manager.AppendKeys({"abc", "xyz"});
    REQUIRE(manager.Columns().size() == 2);

    manager.SetColumnHeader(0, "Alpha");
    CHECK(manager.Columns()[0].header == "Alpha");
    CHECK(manager.Columns()[0].keys == std::vector<std::string>{"abc"});
    CHECK(manager.Columns()[1].header == "xyz");

    // A user may clear the header. The table then shows the keys.
    manager.SetColumnHeader(1, "");
    CHECK(manager.Columns()[1].header.empty());

    // A column that does not exist changes nothing.
    manager.SetColumnHeader(99, "Bogus");
    REQUIRE(manager.Columns().size() == 2);
    CHECK(manager.Columns()[0].header == "Alpha");
}

TEST_CASE("FirstTimeColumnIndex returns the first Type::Time column or nullopt", "[column_layout]")
{
    using Type = ColumnType;

    const LogConfiguration empty;
    CHECK(FirstTimeColumnIndex(ColumnLayout(empty.columns)) == std::nullopt);

    LogConfiguration noTime;
    noTime.columns.push_back({.header = "msg", .type = Type::String});
    noTime.columns.push_back({.header = "level", .type = Type::Level});
    CHECK(FirstTimeColumnIndex(ColumnLayout(noTime.columns)) == std::nullopt);

    LogConfiguration single;
    single.columns.push_back({.header = "msg", .type = Type::String});
    single.columns.push_back({.header = "ts", .type = Type::Time});
    single.columns.push_back({.header = "level", .type = Type::Level});
    CHECK(FirstTimeColumnIndex(ColumnLayout(single.columns)) == 1);

    // First wins: callers rely on this "canonical column" behaviour.
    LogConfiguration twoTimes;
    twoTimes.columns.push_back({.header = "started_at", .type = Type::Time});
    twoTimes.columns.push_back({.header = "msg", .type = Type::String});
    twoTimes.columns.push_back({.header = "ended_at", .type = Type::Time});
    CHECK(FirstTimeColumnIndex(ColumnLayout(twoTimes.columns)) == 0);

    // Index 0 is a real result, not the "not found" sentinel.
    LogConfiguration headTime;
    headTime.columns.push_back({.header = "ts", .type = Type::Time});
    CHECK(FirstTimeColumnIndex(ColumnLayout(headTime.columns)) == 0);
}

TEST_CASE("MoveColumn rotates the columns and keeps their keys", "[column_layout]")
{
    ColumnLayout layout;
    layout.AppendKeys({"a", "b", "c", "d"});

    layout.MoveColumn(2, 0);
    CHECK(layout.Columns()[0].keys == std::vector<std::string>{"c"});
    CHECK(layout.Columns()[1].keys == std::vector<std::string>{"a"});
    CHECK(layout.Columns()[2].keys == std::vector<std::string>{"b"});
    CHECK(layout.Columns()[3].keys == std::vector<std::string>{"d"});

    layout.MoveColumn(0, 3);
    CHECK(layout.Columns()[0].keys == std::vector<std::string>{"a"});
    CHECK(layout.Columns()[3].keys == std::vector<std::string>{"c"});

    // An index out of range or an unchanged position does nothing.
    layout.MoveColumn(1, 1);
    layout.MoveColumn(9, 0);
    layout.MoveColumn(0, 9);
    CHECK(layout.Columns().size() == 4);
    CHECK(layout.Columns()[0].keys == std::vector<std::string>{"a"});
}

TEST_CASE("A print format that no value accepts is replaced on load and never throws", "[column_layout]")
{
    ColumnLayout manager;
    manager.SetColumns(ParseConfiguration(R"({"version":1,"columns":[
        {"header":"latency","keys":["latency"],"printFormat":"{:q}","type":"any","parseFormats":[],"visible":true},
        {"header":"ok","keys":["ok"],"printFormat":"{:.1f}","type":"any","parseFormats":[],"visible":true}
    ]})")
                           .columns);

    const auto &columns = manager.Columns();
    REQUIRE(columns.size() == 2);
    CHECK(columns[0].printFormat == "{}");
    CHECK(columns[1].printFormat == "{:.1f}");

    const std::vector<std::string> warnings = manager.TakeWarnings();
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].contains("latency"));
    CHECK(warnings[0].contains("{:q}"));
    CHECK(manager.TakeWarnings().empty());

    SECTION("A format set on a column later is checked too")
    {
        manager.SetColumnPrintFormat(1, "{:q}");
        CHECK(manager.Columns()[1].printFormat == "{}");
        CHECK(manager.TakeWarnings().size() == 1);
    }

    SECTION("A format that only some value types accept falls back to plain text for the others")
    {
        manager.SetColumnPrintFormat(1, "{:d}");
        REQUIRE(manager.TakeWarnings().empty());
        const std::string fileText = "{}\n";
        auto source = IndexedMemorySource(fileText);
        FileLineSource *sourcePtr = source.get();
        KeyIndex keys;
        std::vector<LogLine> lines;
        lines.push_back(MakeLine(Fields{{"ok", 1.5}}, keys, *sourcePtr, 0));
        LogData data(std::move(source), std::move(lines), std::move(keys));
        const LogTable table = TableFromData(std::move(data), std::move(manager));
        REQUIRE(table.Layout().Columns()[1].printFormat == "{:d}");
        // The "ok" column is the second one, but the table finds cells by key, so ask for its index.
        CHECK_NOTHROW(table.FormattedValueAt(0, 1));
        CHECK(table.FormattedValueAt(0, 1) == "1.5");
    }
}

TEST_CASE("Time print formats are kept as written", "[column_layout]")
{
    const char *const json = R"({"version":1,"columns":[
        {"header":"when","keys":["when"],"printFormat":"{:q}","type":"time","parseFormats":[],"visible":true},
        {"header":"blank","keys":["blank"],"printFormat":"","type":"time","parseFormats":[],"visible":true}
    ]})";

    ColumnLayout manager(ParseConfiguration(json).columns);

    REQUIRE(manager.Columns().size() == 2);
    CHECK(manager.Columns()[0].printFormat == "{:q}");
    CHECK(manager.Columns()[1].printFormat == "%F %H:%M:%S");
    CHECK(manager.TakeWarnings().empty());
}

TEST_CASE("Setting a property of a column that does not exist changes nothing", "[column_layout]")
{
    ColumnLayout layout;
    layout.SetColumns({{.header = "a", .keys = {"a"}, .printFormat = "{}", .type = ColumnType::Any}});
    const Column before = layout.Columns()[0];

    layout.SetColumnType(1, ColumnType::Integer);
    layout.SetColumnAutoDetect(1, !before.autoDetect);
    layout.SetColumnVisible(1, !before.visible);
    layout.SetColumnHeader(1, "b");
    layout.SetColumnPrintFormat(1, "{:x}");
    layout.SetColumnParseFormats(1, {"%F"});

    REQUIRE(layout.Columns().size() == 1);
    const Column &after = layout.Columns()[0];
    CHECK(after.type == before.type);
    CHECK(after.autoDetect == before.autoDetect);
    CHECK(after.visible == before.visible);
    CHECK(after.header == before.header);
    CHECK(after.printFormat == before.printFormat);
    CHECK(after.parseFormats == before.parseFormats);
}
