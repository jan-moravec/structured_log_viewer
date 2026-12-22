/** Compiling conditions and expressions against a table, absent conditions included. */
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

/** A column with one key. */
[[nodiscard]] Column MakeColumn(std::string header, std::string key, ColumnType type)
{
    Column col;
    col.header = std::move(header);
    col.keys = {std::move(key)};
    col.type = type;
    return col;
}

/** An empty table with the given columns, which is all that compiling a filter reads besides dictionaries. */
[[nodiscard]] LogTable TableOf(const std::vector<Column> &columns)
{
    return LogTable(ColumnLayout(columns));
}

[[nodiscard]] Leaf MakeStringLeaf(std::string key, TextMatch match, std::string needle)
{
    return {
        .columnKeys = {std::move(key)},
        .test = TextCondition{.match = match, .pattern = std::move(needle)},
    };
}

[[nodiscard]] Leaf MakeNumberLeaf(std::string key, std::optional<double> minValue, std::optional<double> maxValue)
{
    return {.columnKeys = {std::move(key)}, .test = NumberCondition{.min = minValue, .max = maxValue}};
}

[[nodiscard]] Leaf MakeTimeLeaf(std::string key, std::optional<std::int64_t> begin, std::optional<std::int64_t> end)
{
    return {.columnKeys = {std::move(key)}, .test = TimeCondition{.begin = begin, .end = end}};
}

[[nodiscard]] Leaf MakeBooleanLeaf(std::string key, bool includeTrue, bool includeFalse)
{
    return {
        .columnKeys = {std::move(key)},
        .test = BooleanCondition{.includeTrue = includeTrue, .includeFalse = includeFalse},
    };
}

[[nodiscard]] Leaf MakeEnumLeaf(std::string key, std::vector<std::string> values)
{
    return {.columnKeys = {std::move(key)}, .test = EnumerationCondition{.values = std::move(values)}};
}

[[nodiscard]] const CompiledFilterExpression::Leaf *AsCompiledLeaf(const CompiledFilterExpression &expr)
{
    return std::get_if<CompiledFilterExpression::Leaf>(&expr.node);
}

[[nodiscard]] const CompiledFilterExpression::And *AsCompiledAnd(const CompiledFilterExpression &expr)
{
    return std::get_if<CompiledFilterExpression::And>(&expr.node);
}

[[nodiscard]] const CompiledFilterExpression::Or *AsCompiledOr(const CompiledFilterExpression &expr)
{
    return std::get_if<CompiledFilterExpression::Or>(&expr.node);
}

[[nodiscard]] LogValue At(std::int64_t micros)
{
    return TimeStamp{std::chrono::microseconds{micros}};
}

[[nodiscard]] LogValue Text(const char *value)
{
    return std::string(value);
}

/** A condition on the column v with the cells it has to accept and the cells it has to refuse. */
struct ConditionCase
{
    std::string name;
    ColumnType type;
    Leaf rule;
    std::vector<LogValue> accepted;
    std::vector<LogValue> refused;
};

/** Compiles each condition and evaluates it on a table that holds the accepted and then the refused cells. */
void CheckCases(const std::vector<ConditionCase> &cases)
{
    for (const ConditionCase &testCase : cases)
    {
        INFO(testCase.name);
        std::vector<LogValue> values = testCase.accepted;
        values.insert(values.end(), testCase.refused.begin(), testCase.refused.end());
        const LogTable table = SingleColumnTable("v", testCase.type, values);
        const auto compiled = CompileCondition(testCase.rule, table);
        REQUIRE(compiled.has_value());
        for (std::size_t row = 0; row < values.size(); ++row)
        {
            INFO("row " << row);
            CHECK(MatchesRow(*compiled, table, row) == (row < testCase.accepted.size()));
        }
    }
}

} // namespace

TEST_CASE("Keys that are empty resolve to no column", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", ColumnType::String)};
    CHECK_FALSE(FindColumnByKeys({}, columns).has_value());
}

TEST_CASE("Keys that no column holds resolve to no column", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", ColumnType::String)};
    CHECK(FindColumnByKeys({"missing"}, columns) == std::nullopt);
}

TEST_CASE("Keys resolve to the first column that holds all of them", "[filter_compile]")
{
    Column withAlias;
    withAlias.header = "level";
    withAlias.keys = {"level", "log.level"};
    withAlias.type = ColumnType::String;
    const std::vector<Column> columns{withAlias};
    CHECK(FindColumnByKeys({"level"}, columns) == 0);
}

TEST_CASE("The first of several matching columns wins", "[filter_compile]")
{
    const std::vector<Column> columns{
        MakeColumn("service", "service", ColumnType::String),
        MakeColumn("level", "level", ColumnType::String),
    };
    CHECK(FindColumnByKeys({"level"}, columns) == 1);
}

TEST_CASE("A condition that tests nothing compiles to no predicate", "[filter_compile]")
{
    struct Nothing
    {
        std::string name;
        ColumnType type;
        Leaf rule;
    };
    Leaf keyless = MakeStringLeaf("v", TextMatch::Contains, "warn");
    keyless.columnKeys.clear();
    const std::vector<Nothing> cases{
        {"a key no column has", ColumnType::String, MakeStringLeaf("missing", TextMatch::Contains, "warn")},
        {"no keys at all", ColumnType::String, keyless},
        {"only column keys", ColumnType::String, Leaf{.columnKeys = {"v"}, .test = {}}},
        {"an empty substring", ColumnType::String, MakeStringLeaf("v", TextMatch::Contains, "")},
        {"an empty wildcard", ColumnType::String, MakeStringLeaf("v", TextMatch::Wildcard, "")},
        {"an empty regular expression", ColumnType::String, MakeStringLeaf("v", TextMatch::RegularExpression, "")},
        {"a time range without bounds", ColumnType::Time, MakeTimeLeaf("v", std::nullopt, std::nullopt)},
        {"a number range without bounds", ColumnType::Number, MakeNumberLeaf("v", std::nullopt, std::nullopt)},
        {"a boolean with neither value", ColumnType::Boolean, MakeBooleanLeaf("v", false, false)},
        {"an enumeration without values", ColumnType::Enumeration, MakeEnumLeaf("v", {})},
        {"a level column that has no ranks yet", ColumnType::Level, MakeEnumLeaf("v", {"Info"})},
    };
    for (const Nothing &nothing : cases)
    {
        INFO(nothing.name);
        const LogTable table = TableOf({MakeColumn("v", "v", nothing.type)});
        CHECK_FALSE(CompileCondition(nothing.rule, table).has_value());
    }
}

TEST_CASE("CompileCondition finds its column by the keys", "[filter_compile]")
{
    const std::vector<Column> columns{
        MakeColumn("service", "service", ColumnType::String),
        MakeColumn("message", "msg", ColumnType::String),
    };
    const auto compiled = CompileCondition(MakeStringLeaf("msg", TextMatch::Contains, "warn"), TableOf(columns));
    REQUIRE(compiled.has_value());
    const auto *predicate = std::get_if<TextRowPredicate>(&*compiled);
    REQUIRE(predicate != nullptr);
    CHECK(predicate->ColumnIndex() == 1);
}

TEST_CASE("A time condition accepts the times within its bounds", "[filter_compile]")
{
    CheckCases({
        {"a lower bound",
         ColumnType::Time,
         MakeTimeLeaf("v", std::int64_t{100}, std::nullopt),
         {At(100), At(101), At(5000)},
         {At(0), At(99)}},
        {"an upper bound",
         ColumnType::Time,
         MakeTimeLeaf("v", std::nullopt, std::int64_t{100}),
         {At(0), At(99), At(100)},
         {At(101), At(5000)}},
        {"both bounds",
         ColumnType::Time,
         MakeTimeLeaf("v", std::int64_t{100}, std::int64_t{200}),
         {At(100), At(150), At(200)},
         {At(99), At(201)}},
    });
}

TEST_CASE("An impossible time range rejects every row", "[filter_compile]")
{
    // A saved filter can hold a range that ends before it begins. It must keep matching no row rather than be dropped,
    // which would match every row.
    const std::vector<Column> columns{MakeColumn("ts", "ts", ColumnType::Time)};
    const LogTable table = TableOf(columns);
    for (const Leaf &rule : {
             MakeTimeLeaf("ts", std::nullopt, std::int64_t{-1}),
             MakeTimeLeaf("ts", std::int64_t{-100}, std::int64_t{-10}),
             MakeTimeLeaf("ts", std::int64_t{1000}, std::int64_t{10}),
         })
    {
        const auto compiled = CompileCondition(rule, table);
        REQUIRE(compiled.has_value());
        CHECK_FALSE(std::holds_alternative<TimeRangeRowPredicate>(*compiled));
        CHECK_FALSE(MatchesRow(*compiled, table, 0));
    }
}

TEST_CASE("A number condition accepts the values within its bounds", "[filter_compile]")
{
    CheckCases({
        {"a lower bound",
         ColumnType::Number,
         MakeNumberLeaf("v", 100.0, std::nullopt),
         {100.0, 100.5, std::int64_t{101}},
         {99.5, std::int64_t{-100}}},
        {"an upper bound",
         ColumnType::Number,
         MakeNumberLeaf("v", std::nullopt, 100.0),
         {100.0, std::int64_t{-100}},
         {100.5, std::int64_t{101}}},
        {"both bounds",
         ColumnType::Number,
         MakeNumberLeaf("v", 10.0, 20.0),
         {10.0, std::int64_t{15}, 20.0},
         {9.5, 20.5}},
    });
}

TEST_CASE("A boolean condition accepts the selected values", "[filter_compile]")
{
    CheckCases({
        {"true only", ColumnType::Boolean, MakeBooleanLeaf("v", true, false), {true}, {false}},
        {"false only", ColumnType::Boolean, MakeBooleanLeaf("v", false, true), {false}, {true}},
        {"both by default",
         ColumnType::Boolean,
         Leaf{.columnKeys = {"v"}, .test = BooleanCondition{}},
         {true, false},
         {}},
    });
}

TEST_CASE("An enumeration condition accepts the selected values", "[filter_compile]")
{
    CheckCases({
        {"two of three values",
         ColumnType::Enumeration,
         MakeEnumLeaf("v", {"Info", "Warn"}),
         {Text("Info"), Text("Warn")},
         {Text("Error")}},
        {"a value that no row has", ColumnType::Enumeration, MakeEnumLeaf("v", {"Trace"}), {}, {Text("Info")}},
    });
}

TEST_CASE("A text condition accepts the texts that match", "[filter_compile]")
{
    CheckCases({
        {"a substring",
         ColumnType::String,
         MakeStringLeaf("v", TextMatch::Contains, "warn"),
         {Text("warn"), Text("a warning")},
         {Text("info"), Text("")}},
        {"an exact text",
         ColumnType::String,
         MakeStringLeaf("v", TextMatch::Exactly, "warn"),
         {Text("warn")},
         {Text("warning")}},
        {"an exact empty text",
         ColumnType::String,
         MakeStringLeaf("v", TextMatch::Exactly, ""),
         {Text("")},
         {Text("x")}},
        {"a wildcard",
         ColumnType::String,
         MakeStringLeaf("v", TextMatch::Wildcard, "w?rn*"),
         {Text("warn"), Text("warning")},
         {Text("wrn")}},
        {"a regular expression",
         ColumnType::String,
         MakeStringLeaf("v", TextMatch::RegularExpression, "^w.+n$"),
         {Text("warn")},
         {Text("a warn"), Text("wn")}},
    });
}

TEST_CASE("An empty AND compiles to a filter that matches every row", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", ColumnType::String)};
    const FilterExpression expr = MakeAnd({});
    const auto compiled = CompileFilter(expr, TableOf(columns));
    CHECK(AcceptsEverything(compiled));
}

TEST_CASE("An AND whose children are all absent matches every row", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", ColumnType::String)};
    // Both leaves name an unknown column, so the whole AND is absent.
    std::vector<FilterExpression> children;
    children.push_back(MakeLeaf(MakeStringLeaf("missing_a", TextMatch::Contains, "x")));
    children.push_back(MakeLeaf(MakeStringLeaf("missing_b", TextMatch::Contains, "y")));
    const FilterExpression expr = MakeAnd(std::move(children));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    CHECK(AcceptsEverything(compiled));
}

TEST_CASE("An OR whose children are all absent matches every row", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", ColumnType::String)};
    std::vector<FilterExpression> children;
    children.push_back(MakeLeaf(MakeStringLeaf("missing_a", TextMatch::Contains, "x")));
    children.push_back(MakeLeaf(MakeStringLeaf("missing_b", TextMatch::Contains, "y")));
    const FilterExpression expr = MakeOr(std::move(children));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    CHECK(AcceptsEverything(compiled));
}

TEST_CASE("A NOT of an absent child at the root matches every row", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", ColumnType::String)};
    const FilterExpression expr = MakeNot(MakeLeaf(MakeStringLeaf("missing", TextMatch::Contains, "x")));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    CHECK(AcceptsEverything(compiled));
}

TEST_CASE("A NOT without a child compiles to a filter that matches every row", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("level", "level", ColumnType::String)};
    FilterExpression expr;
    expr.node = FilterExpression::Not{};
    const auto compiled = CompileFilter(expr, TableOf(columns));
    CHECK(AcceptsEverything(compiled));
}

TEST_CASE("An AND drops an absent child", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", ColumnType::String)};
    std::vector<FilterExpression> children;
    children.push_back(MakeLeaf(MakeStringLeaf("svc", TextMatch::Contains, "auth")));
    children.push_back(MakeLeaf(MakeStringLeaf("missing", TextMatch::Contains, "x")));
    const FilterExpression expr = MakeAnd(std::move(children));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    const auto *andNode = AsCompiledAnd(compiled);
    REQUIRE(andNode != nullptr);
    // The leaf of the unknown column is dropped and the other one stays.
    REQUIRE(andNode->children.size() == std::size_t{1});
    REQUIRE(AsCompiledLeaf(andNode->children.front()) != nullptr);
}

TEST_CASE("An OR drops an absent child", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", ColumnType::String)};
    std::vector<FilterExpression> children;
    children.push_back(MakeLeaf(MakeStringLeaf("svc", TextMatch::Contains, "auth")));
    children.push_back(MakeLeaf(MakeStringLeaf("missing", TextMatch::Contains, "x")));
    const FilterExpression expr = MakeOr(std::move(children));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    const auto *orNode = AsCompiledOr(compiled);
    REQUIRE(orNode != nullptr);
    REQUIRE(orNode->children.size() == std::size_t{1});
    REQUIRE(AsCompiledLeaf(orNode->children.front()) != nullptr);
}

TEST_CASE("An OR with only absent children is dropped from its AND", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", ColumnType::String)};
    std::vector<FilterExpression> orChildren;
    orChildren.push_back(MakeLeaf(MakeStringLeaf("missing_a", TextMatch::Contains, "x")));
    orChildren.push_back(MakeLeaf(MakeStringLeaf("missing_b", TextMatch::Contains, "y")));

    std::vector<FilterExpression> topChildren;
    topChildren.push_back(MakeLeaf(MakeStringLeaf("svc", TextMatch::Contains, "auth")));
    topChildren.push_back(MakeOr(std::move(orChildren)));

    const FilterExpression expr = MakeAnd(std::move(topChildren));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    const auto *andNode = AsCompiledAnd(compiled);
    REQUIRE(andNode != nullptr);
    REQUIRE(andNode->children.size() == std::size_t{1});
}

TEST_CASE("A column that two conditions use is referenced once", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", ColumnType::String)};
    std::vector<FilterExpression> children;
    children.push_back(MakeLeaf(MakeStringLeaf("svc", TextMatch::Contains, "auth")));
    children.push_back(MakeLeaf(MakeStringLeaf("svc", TextMatch::Contains, "backend")));
    const FilterExpression expr = MakeAnd(std::move(children));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    REQUIRE(compiled.referencedColumns.size() == std::size_t{1});
    CHECK(compiled.referencedColumns.front() == std::size_t{0});
}

TEST_CASE("The referenced columns are sorted and distinct", "[filter_compile]")
{
    const std::vector<Column> columns{
        MakeColumn("svc", "svc", ColumnType::String),
        MakeColumn("level", "level", ColumnType::String),
    };
    std::vector<FilterExpression> children;
    // The columns are named in reverse order, so an order taken from the input would show.
    children.push_back(MakeLeaf(MakeStringLeaf("level", TextMatch::Contains, "warn")));
    children.push_back(MakeLeaf(MakeStringLeaf("svc", TextMatch::Contains, "auth")));
    const FilterExpression expr = MakeAnd(std::move(children));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    REQUIRE(compiled.referencedColumns.size() == std::size_t{2});
    CHECK(compiled.referencedColumns[0] == std::size_t{0});
    CHECK(compiled.referencedColumns[1] == std::size_t{1});
}

TEST_CASE("A single leaf compiles to a leaf", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", ColumnType::String)};
    const FilterExpression expr = MakeLeaf(MakeStringLeaf("svc", TextMatch::Contains, "auth"));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    REQUIRE(AsCompiledLeaf(compiled) != nullptr);
}

TEST_CASE("A NOT of a condition that compiles stays a NOT", "[filter_compile]")
{
    const std::vector<Column> columns{MakeColumn("svc", "svc", ColumnType::String)};
    const FilterExpression expr = MakeNot(MakeLeaf(MakeStringLeaf("svc", TextMatch::Contains, "auth")));
    const auto compiled = CompileFilter(expr, TableOf(columns));
    const auto *notNode = std::get_if<CompiledFilterExpression::Not>(&compiled.node);
    REQUIRE(notNode != nullptr);
    REQUIRE(notNode->child != nullptr);
    REQUIRE(AsCompiledLeaf(*notNode->child) != nullptr);
}

namespace
{

LogTable TableOf(LogData data)
{
    return TableFromData(std::move(data), ColumnLayout{});
}

} // namespace

TEST_CASE("A level selection with no matching rows matches nothing", "[filter_compile]")
{
    ParseResult result = ParseText(JsonSpec(), "{\"level\":\"info\"}\n{\"level\":\"warn\"}\n{\"level\":\"info\"}\n");
    const LogTable table = TableOf(std::move(result.data));
    const auto &columns = table.Layout().Columns();
    CHECK(columns.at(0).type == ColumnType::Level);

    const auto rowsFor = [&](const char *query) {
        const auto expression = ParseQuery(query, TimeZoneContext{});
        REQUIRE(expression.has_value());
        return FilterAcceptedRows(table, CompileFilter(*expression, table)).size();
    };
    CHECK(rowsFor("level IN [Trace]") == 0);
    CHECK(rowsFor("level IN [Warn]") == 1);
    CHECK(rowsFor("NOT level IN [Trace]") == 3);
}

TEST_CASE("FindFilterProblems reports unknown columns and invalid patterns", "[filter_compile]")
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
