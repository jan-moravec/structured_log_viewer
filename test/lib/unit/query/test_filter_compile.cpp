// Compiles conditions and expressions against a table. Covers absent conditions and combinator propagation.
#include <loglib_test/format_specs.hpp>
#include <loglib_test/parse_only.hpp>
#include <loglib_test/tables.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <catch2/catch_all.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

using Column = loglib::Column;
using Leaf = loglib::FilterCondition;

/// One-column fixture bound to @p key.
[[nodiscard]] Column MakeColumn(std::string header, std::string key, loglib::ColumnType type)
{
    Column col;
    col.header = std::move(header);
    col.keys = {std::move(key)};
    col.type = type;
    return col;
}

/// An empty table that has the given columns, which is all that compiling a filter reads besides dictionaries.
[[nodiscard]] loglib::LogTable TableOf(const std::vector<Column> &columns)
{
    return loglib::LogTable(loglib::ColumnLayout(columns));
}

[[nodiscard]] Leaf MakeStringLeaf(std::string key, loglib::TextMatch match, std::string needle)
{
    return {
        .columnKeys = {std::move(key)},
        .test = loglib::TextCondition{.match = match, .pattern = std::move(needle)},
    };
}

[[nodiscard]] Leaf MakeNumberLeaf(std::string key, std::optional<double> minValue, std::optional<double> maxValue)
{
    return {.columnKeys = {std::move(key)}, .test = loglib::NumberCondition{.min = minValue, .max = maxValue}};
}

[[nodiscard]] Leaf MakeTimeLeaf(std::string key, std::optional<std::int64_t> begin, std::optional<std::int64_t> end)
{
    return {.columnKeys = {std::move(key)}, .test = loglib::TimeCondition{.begin = begin, .end = end}};
}

[[nodiscard]] Leaf MakeBooleanLeaf(std::string key, bool includeTrue, bool includeFalse)
{
    return {
        .columnKeys = {std::move(key)},
        .test = loglib::BooleanCondition{.includeTrue = includeTrue, .includeFalse = includeFalse},
    };
}

[[nodiscard]] Leaf MakeEnumLeaf(std::string key, std::vector<std::string> values)
{
    return {.columnKeys = {std::move(key)}, .test = loglib::EnumerationCondition{.values = std::move(values)}};
}

[[nodiscard]] const loglib::CompiledFilterExpression::Leaf *AsCompiledLeaf(const loglib::CompiledFilterExpression &expr)
{
    return std::get_if<loglib::CompiledFilterExpression::Leaf>(&expr.node);
}

[[nodiscard]] const loglib::CompiledFilterExpression::And *AsCompiledAnd(const loglib::CompiledFilterExpression &expr)
{
    return std::get_if<loglib::CompiledFilterExpression::And>(&expr.node);
}

[[nodiscard]] const loglib::CompiledFilterExpression::Or *AsCompiledOr(const loglib::CompiledFilterExpression &expr)
{
    return std::get_if<loglib::CompiledFilterExpression::Or>(&expr.node);
}

[[nodiscard]] loglib::LogValue At(std::int64_t micros)
{
    return loglib::TimeStamp{std::chrono::microseconds{micros}};
}

[[nodiscard]] loglib::LogValue Text(const char *value)
{
    return std::string(value);
}

/** A condition on the column v with the cells it has to accept and the cells it has to refuse. */
struct ConditionCase
{
    std::string name;
    loglib::ColumnType type;
    Leaf rule;
    std::vector<loglib::LogValue> accepted;
    std::vector<loglib::LogValue> refused;
};

/** Compiles each condition and evaluates it on a table that holds the accepted and then the refused cells. */
void CheckCases(const std::vector<ConditionCase> &cases)
{
    for (const ConditionCase &testCase : cases)
    {
        INFO(testCase.name);
        std::vector<loglib::LogValue> values = testCase.accepted;
        values.insert(values.end(), testCase.refused.begin(), testCase.refused.end());
        const loglib::LogTable table = SingleColumnTable("v", testCase.type, values);
        const auto compiled = loglib::CompileCondition(testCase.rule, table);
        REQUIRE(compiled.has_value());
        for (std::size_t row = 0; row < values.size(); ++row)
        {
            INFO("row " << row);
            CHECK(loglib::MatchesRow(*compiled, table, row) == (row < testCase.accepted.size()));
        }
    }
}

} // namespace

TEST_CASE("ResolveEmptyKeysReturnsMinusOne", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", loglib::ColumnType::String)};
    REQUIRE_FALSE(loglib::FindColumnByKeys({}, columns).has_value());
}

TEST_CASE("ResolveKeysNoMatchReturnsMinusOne", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", loglib::ColumnType::String)};
    REQUIRE(loglib::FindColumnByKeys({"missing"}, columns) == std::nullopt);
}

TEST_CASE("ResolveKeysSubsetMatchesFirstColumn", "[filter_compile]")
{
    Column withAlias;
    withAlias.header = "level";
    withAlias.keys = {"level", "log.level"};
    withAlias.type = loglib::ColumnType::String;
    const std::vector<Column> columns{withAlias};
    REQUIRE(loglib::FindColumnByKeys({"level"}, columns) == 0);
}

TEST_CASE("ResolveKeysReturnsFirstMatchIndex", "[filter_compile]")
{
    const std::vector<Column> columns{
        MakeColumn("service", "service", loglib::ColumnType::String),
        MakeColumn("level", "level", loglib::ColumnType::String),
    };
    REQUIRE(loglib::FindColumnByKeys({"level"}, columns) == 1);
}

TEST_CASE("A condition that tests nothing compiles to no predicate", "[filter_compile]")
{
    struct Nothing
    {
        std::string name;
        loglib::ColumnType type;
        Leaf rule;
    };
    Leaf keyless = MakeStringLeaf("v", loglib::TextMatch::Contains, "warn");
    keyless.columnKeys.clear();
    const std::vector<Nothing> cases{
        {"a key no column has",
         loglib::ColumnType::String,
         MakeStringLeaf("missing", loglib::TextMatch::Contains, "warn")},
        {"no keys at all", loglib::ColumnType::String, keyless},
        {"only column keys", loglib::ColumnType::String, Leaf{.columnKeys = {"v"}, .test = {}}},
        {"an empty substring", loglib::ColumnType::String, MakeStringLeaf("v", loglib::TextMatch::Contains, "")},
        {"an empty wildcard", loglib::ColumnType::String, MakeStringLeaf("v", loglib::TextMatch::Wildcard, "")},
        {"an empty regular expression",
         loglib::ColumnType::String,
         MakeStringLeaf("v", loglib::TextMatch::RegularExpression, "")},
        {"a time range without bounds", loglib::ColumnType::Time, MakeTimeLeaf("v", std::nullopt, std::nullopt)},
        {"a number range without bounds", loglib::ColumnType::Number, MakeNumberLeaf("v", std::nullopt, std::nullopt)},
        {"a boolean with neither value", loglib::ColumnType::Boolean, MakeBooleanLeaf("v", false, false)},
        {"an enumeration without values", loglib::ColumnType::Enumeration, MakeEnumLeaf("v", {})},
        {"a level column that has no ranks yet", loglib::ColumnType::Level, MakeEnumLeaf("v", {"Info"})},
    };
    for (const Nothing &nothing : cases)
    {
        INFO(nothing.name);
        const loglib::LogTable table = TableOf({MakeColumn("v", "v", nothing.type)});
        CHECK_FALSE(loglib::CompileCondition(nothing.rule, table).has_value());
    }
}

TEST_CASE("CompileConditionFindsItsColumnByKeys", "[filter_compile]")
{
    const std::vector<Column> columns{
        MakeColumn("service", "service", loglib::ColumnType::String),
        MakeColumn("message", "msg", loglib::ColumnType::String),
    };
    const auto compiled =
        loglib::CompileCondition(MakeStringLeaf("msg", loglib::TextMatch::Contains, "warn"), TableOf(columns));
    REQUIRE(compiled.has_value());
    const auto *predicate = std::get_if<loglib::TextRowPredicate>(&*compiled);
    REQUIRE(predicate != nullptr);
    CHECK(predicate->ColumnIndex() == 1);
}

TEST_CASE("A time condition accepts the times within its bounds", "[filter_compile]")
{
    CheckCases({
        {"a lower bound",
         loglib::ColumnType::Time,
         MakeTimeLeaf("v", std::int64_t{100}, std::nullopt),
         {At(100), At(101), At(5000)},
         {At(0), At(99)}},
        {"an upper bound",
         loglib::ColumnType::Time,
         MakeTimeLeaf("v", std::nullopt, std::int64_t{100}),
         {At(0), At(99), At(100)},
         {At(101), At(5000)}},
        {"both bounds",
         loglib::ColumnType::Time,
         MakeTimeLeaf("v", std::int64_t{100}, std::int64_t{200}),
         {At(100), At(150), At(200)},
         {At(99), At(201)}},
    });
}

TEST_CASE("CompileTimeLeafImpossibleRangeRejectsEveryRow", "[filter_compile]")
{
    // A saved filter can hold a range that ends before the epoch or before it begins. It must keep matching no row
    // rather than be dropped, which would match every row.
    const std::vector<Column> columns{MakeColumn("ts", "ts", loglib::ColumnType::Time)};
    const loglib::LogTable table = TableOf(columns);
    for (const Leaf &rule : {
             MakeTimeLeaf("ts", std::nullopt, std::int64_t{-1}),
             MakeTimeLeaf("ts", std::int64_t{-100}, std::int64_t{-10}),
             MakeTimeLeaf("ts", std::int64_t{1000}, std::int64_t{10}),
         })
    {
        const auto compiled = loglib::CompileCondition(rule, table);
        REQUIRE(compiled.has_value());
        CHECK_FALSE(std::holds_alternative<loglib::TimeRangeRowPredicate>(*compiled));
        CHECK_FALSE(loglib::MatchesRow(*compiled, table, 0));
    }
}

TEST_CASE("A number condition accepts the values within its bounds", "[filter_compile]")
{
    CheckCases({
        {"a lower bound",
         loglib::ColumnType::Number,
         MakeNumberLeaf("v", 100.0, std::nullopt),
         {100.0, 100.5, std::int64_t{101}},
         {99.5, std::int64_t{-100}}},
        {"an upper bound",
         loglib::ColumnType::Number,
         MakeNumberLeaf("v", std::nullopt, 100.0),
         {100.0, std::int64_t{-100}},
         {100.5, std::int64_t{101}}},
        {"both bounds",
         loglib::ColumnType::Number,
         MakeNumberLeaf("v", 10.0, 20.0),
         {10.0, std::int64_t{15}, 20.0},
         {9.5, 20.5}},
    });
}

TEST_CASE("A boolean condition accepts the selected values", "[filter_compile]")
{
    CheckCases({
        {"true only", loglib::ColumnType::Boolean, MakeBooleanLeaf("v", true, false), {true}, {false}},
        {"false only", loglib::ColumnType::Boolean, MakeBooleanLeaf("v", false, true), {false}, {true}},
        {"both by default",
         loglib::ColumnType::Boolean,
         Leaf{.columnKeys = {"v"}, .test = loglib::BooleanCondition{}},
         {true, false},
         {}},
    });
}

TEST_CASE("An enumeration condition accepts the selected values", "[filter_compile]")
{
    CheckCases({
        {"two of three values",
         loglib::ColumnType::Enumeration,
         MakeEnumLeaf("v", {"Info", "Warn"}),
         {Text("Info"), Text("Warn")},
         {Text("Error")}},
        {"a value that no row has", loglib::ColumnType::Enumeration, MakeEnumLeaf("v", {"Trace"}), {}, {Text("Info")}},
    });
}

TEST_CASE("A text condition accepts the texts that match", "[filter_compile]")
{
    CheckCases({
        {"a substring",
         loglib::ColumnType::String,
         MakeStringLeaf("v", loglib::TextMatch::Contains, "warn"),
         {Text("warn"), Text("a warning")},
         {Text("info"), Text("")}},
        {"an exact text",
         loglib::ColumnType::String,
         MakeStringLeaf("v", loglib::TextMatch::Exactly, "warn"),
         {Text("warn")},
         {Text("warning")}},
        {"an exact empty text",
         loglib::ColumnType::String,
         MakeStringLeaf("v", loglib::TextMatch::Exactly, ""),
         {Text("")},
         {Text("x")}},
        {"a wildcard",
         loglib::ColumnType::String,
         MakeStringLeaf("v", loglib::TextMatch::Wildcard, "w?rn*"),
         {Text("warn"), Text("warning")},
         {Text("wrn")}},
        {"a regular expression",
         loglib::ColumnType::String,
         MakeStringLeaf("v", loglib::TextMatch::RegularExpression, "^w.+n$"),
         {Text("warn")},
         {Text("a warn"), Text("wn")}},
    });
}

TEST_CASE("CompileExprEmptyInputAndIsMatchAll", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", loglib::ColumnType::String)};
    const loglib::FilterExpression expr = loglib::MakeAnd({});
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    REQUIRE(loglib::AcceptsEverything(compiled));
}

TEST_CASE("CompileExprAllAbsentAndAtRootRendersMatchAll", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", loglib::ColumnType::String)};
    // Both leaves reference an unknown column; the entire
    // `And` compiles absent.
    std::vector<loglib::FilterExpression> children;
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("missing_a", loglib::TextMatch::Contains, "x")));
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("missing_b", loglib::TextMatch::Contains, "y")));
    const loglib::FilterExpression expr = loglib::MakeAnd(std::move(children));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    REQUIRE(loglib::AcceptsEverything(compiled));
}

TEST_CASE("CompileExprAllAbsentOrAtRootRendersMatchAll", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", loglib::ColumnType::String)};
    std::vector<loglib::FilterExpression> children;
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("missing_a", loglib::TextMatch::Contains, "x")));
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("missing_b", loglib::TextMatch::Contains, "y")));
    const loglib::FilterExpression expr = loglib::MakeOr(std::move(children));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    REQUIRE(loglib::AcceptsEverything(compiled));
}

TEST_CASE("CompileExprNotOverAbsentChildAtRootRendersMatchAll", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", loglib::ColumnType::String)};
    const loglib::FilterExpression expr =
        loglib::MakeNot(loglib::MakeLeaf(MakeStringLeaf("missing", loglib::TextMatch::Contains, "x")));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    REQUIRE(loglib::AcceptsEverything(compiled));
}

TEST_CASE("CompileExprNotNullChildIsMatchAll", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", loglib::ColumnType::String)};
    loglib::FilterExpression expr;
    expr.node = loglib::FilterExpression::Not{};
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    REQUIRE(loglib::AcceptsEverything(compiled));
}

TEST_CASE("CompileExprAndDropsAbsentChild", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", loglib::ColumnType::String)};
    std::vector<loglib::FilterExpression> children;
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("svc", loglib::TextMatch::Contains, "auth")));
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("missing", loglib::TextMatch::Contains, "x")));
    const loglib::FilterExpression expr = loglib::MakeAnd(std::move(children));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    const auto *andNode = AsCompiledAnd(compiled);
    REQUIRE(andNode != nullptr);
    // The `missing` leaf dropped; the `svc` leaf survived.
    REQUIRE(andNode->children.size() == std::size_t{1});
    REQUIRE(AsCompiledLeaf(andNode->children.front()) != nullptr);
}

TEST_CASE("CompileExprOrDropsAbsentChild", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", loglib::ColumnType::String)};
    std::vector<loglib::FilterExpression> children;
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("svc", loglib::TextMatch::Contains, "auth")));
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("missing", loglib::TextMatch::Contains, "x")));
    const loglib::FilterExpression expr = loglib::MakeOr(std::move(children));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    const auto *orNode = AsCompiledOr(compiled);
    REQUIRE(orNode != nullptr);
    REQUIRE(orNode->children.size() == std::size_t{1});
    REQUIRE(AsCompiledLeaf(orNode->children.front()) != nullptr);
}

TEST_CASE("CompileExprNestedAllAbsentOrDropsFromAnd", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", loglib::ColumnType::String)};
    std::vector<loglib::FilterExpression> orChildren;
    orChildren.push_back(loglib::MakeLeaf(MakeStringLeaf("missing_a", loglib::TextMatch::Contains, "x")));
    orChildren.push_back(loglib::MakeLeaf(MakeStringLeaf("missing_b", loglib::TextMatch::Contains, "y")));

    std::vector<loglib::FilterExpression> topChildren;
    topChildren.push_back(loglib::MakeLeaf(MakeStringLeaf("svc", loglib::TextMatch::Contains, "auth")));
    topChildren.push_back(loglib::MakeOr(std::move(orChildren)));

    const loglib::FilterExpression expr = loglib::MakeAnd(std::move(topChildren));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    const auto *andNode = AsCompiledAnd(compiled);
    REQUIRE(andNode != nullptr);
    REQUIRE(andNode->children.size() == std::size_t{1});
}

TEST_CASE("CompileExprReferencedColumnsAreDeduped", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", loglib::ColumnType::String)};
    std::vector<loglib::FilterExpression> children;
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("svc", loglib::TextMatch::Contains, "auth")));
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("svc", loglib::TextMatch::Contains, "backend")));
    const loglib::FilterExpression expr = loglib::MakeAnd(std::move(children));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    REQUIRE(compiled.referencedColumns.size() == std::size_t{1});
    REQUIRE(compiled.referencedColumns.front() == std::size_t{0});
}

TEST_CASE("CompileExprReferencedColumnsAreSortedAndDistinct", "[filter_compile]")
{
    const std::vector<Column> columns{
        MakeColumn("svc", "svc", loglib::ColumnType::String),
        MakeColumn("level", "level", loglib::ColumnType::String),
    };
    std::vector<loglib::FilterExpression> children;
    // Deliberately reverse the "natural" order so a bug that
    // used input-order would fail this test.
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("level", loglib::TextMatch::Contains, "warn")));
    children.push_back(loglib::MakeLeaf(MakeStringLeaf("svc", loglib::TextMatch::Contains, "auth")));
    const loglib::FilterExpression expr = loglib::MakeAnd(std::move(children));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    REQUIRE(compiled.referencedColumns.size() == std::size_t{2});
    REQUIRE(compiled.referencedColumns[0] == std::size_t{0});
    REQUIRE(compiled.referencedColumns[1] == std::size_t{1});
}

TEST_CASE("CompileExprSingleLeafStaysLeaf", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", loglib::ColumnType::String)};
    const loglib::FilterExpression expr = loglib::MakeLeaf(MakeStringLeaf("svc", loglib::TextMatch::Contains, "auth"));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    REQUIRE(AsCompiledLeaf(compiled) != nullptr);
}

TEST_CASE("CompileExprNotOverResolvableLeafProducesNot", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", loglib::ColumnType::String)};
    const loglib::FilterExpression expr =
        loglib::MakeNot(loglib::MakeLeaf(MakeStringLeaf("svc", loglib::TextMatch::Contains, "auth")));
    const auto compiled = loglib::CompileFilter(expr, TableOf(columns));
    const auto *notNode = std::get_if<loglib::CompiledFilterExpression::Not>(&compiled.node);
    REQUIRE(notNode != nullptr);
    REQUIRE(notNode->child != nullptr);
    REQUIRE(AsCompiledLeaf(*notNode->child) != nullptr);
}

namespace
{

LogTable TableOf(LogData data)
{
    return loglib_test::TableFromData(std::move(data), ColumnLayout{});
}

} // namespace

TEST_CASE("A level selection with no matching rows matches nothing", "[filter_compile][level][regression]")
{
    ParseResult result = ParseText(JsonSpec(), "{\"level\":\"info\"}\n{\"level\":\"warn\"}\n{\"level\":\"info\"}\n");
    const LogTable table = TableOf(std::move(result.data));
    const auto &columns = table.Layout().Columns();
    REQUIRE(columns.at(0).type == ColumnType::Level);

    const auto rowsFor = [&](const char *query) {
        const auto expression = ParseQuery(query, TimeZoneContext{});
        REQUIRE(expression.has_value());
        return FilterAcceptedRows(table, CompileFilter(*expression, table)).size();
    };
    CHECK(rowsFor("level IN [Trace]") == 0);
    CHECK(rowsFor("level IN [Warn]") == 1);
    CHECK(rowsFor("NOT level IN [Trace]") == 3);
}

TEST_CASE("FindFilterProblems reports unknown columns and invalid patterns", "[filter_compile][problems][regression]")
{
    const ColumnLayout layout({Column{.header = "msg", .keys = {"msg"}}});
    const auto problemsFor = [&](const char *query) {
        const auto expression = ParseQuery(query, TimeZoneContext{});
        REQUIRE(expression.has_value());
        return FindFilterProblems(*expression, layout);
    };
    CHECK(problemsFor("msg:ok").empty());
    CHECK(problemsFor("msg~/ok/").empty());
    CHECK(problemsFor("nosuch:x").size() == 1);
    CHECK(problemsFor("NOT nosuch:x").size() == 1);
    CHECK(problemsFor("msg~/(/").size() == 1);
    CHECK(problemsFor("msg:a OR (nosuch:x AND msg~/(/)").size() == 2);
}
