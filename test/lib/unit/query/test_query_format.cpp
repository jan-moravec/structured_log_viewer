#include <loglib/config/filter_expression.hpp>
#include <loglib/query/query_format.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;

namespace
{

/** Parses a query with UTC as the zone for timestamps without an offset. */
std::expected<FilterExpression, ValidationError> ParseQuery(std::string_view input)
{
    return ParseQuery(input, TimeZoneContext{});
}

/** The parsed query. A query that does not parse fails the case and gives the default expression. */
FilterExpression ParseOrFail(std::string_view input)
{
    auto parsed = ParseQuery(input);
    if (!parsed.has_value())
    {
        FAIL_CHECK("parse failed at offset " << parsed.error().offset.value_or(0) << ": " << parsed.error().message);
        return {};
    }
    return std::move(*parsed);
}

} // namespace

TEST_CASE("Formatted simple leaves parse back to the same filter", "[query_format]")
{
    struct Case
    {
        std::string query;
    };
    const Case cases[] = {
        {"service:auth"},
        {"service=\"exact match\""},
        {"latency=42"},
        {"latency>=100"},
        {"latency<=100"},
        {"succeeded=true"},
        {"succeeded=false"},
        {"level in [Info, Warn]"},
        {"NOT service:auth"},
    };
    for (const auto &c : cases)
    {
        CAPTURE(c.query);
        auto parsed = ParseQuery(c.query);
        REQUIRE(parsed.has_value());
        const std::string formatted = FormatExpression(*parsed);
        auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        // The trees are compared, not the texts, because the formatter may spell a query differently.
        CHECK(*parsed == *reparsed);
    }
}

TEST_CASE("Formatted composite trees parse back to the same filter", "[query_format]")
{
    const std::string query = "service:auth AND (level in [Warn, Error] OR NOT path:health)";
    const auto parsed = ParseQuery(query);
    REQUIRE(parsed.has_value());
    const std::string formatted = FormatExpression(*parsed);
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(*parsed == *reparsed);
}

TEST_CASE("Exclusive bounds next to zero survive formatting", "[query_format]")
{
    // An exclusive bound is stored as the next double, which for zero is the smallest subnormal number.
    for (const std::string query : {"latency>0", "latency<0", "latency<2.5", "latency>-1"})
    {
        CAPTURE(query);
        const auto parsed = ParseQuery(query);
        REQUIRE(parsed.has_value());
        const std::string formatted = FormatExpression(*parsed);
        CAPTURE(formatted);
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        CHECK(*parsed == *reparsed);
    }
}

TEST_CASE("A number bound is formatted the way it was written", "[query_format]")
{
    for (const std::string query : {
             "latency>100",
             "latency<100",
             "latency>=100",
             "latency<=100",
             "latency>0",
             "latency<0",
             "latency>0.1",
             "latency<=0.1",
             "latency<-2.5",
             "latency>100000",
             "latency>=1500000",
             "latency>1.7976931348623157e+308",
         })
    {
        const auto parsed = ParseQuery(query);
        REQUIRE(parsed.has_value());
        CHECK(FormatExpression(*parsed) == query);
    }
}

TEST_CASE("Numbers get an exponent only when they are very large or very small", "[query_format]")
{
    CHECK(FormatNumber(0.0) == "0");
    CHECK(FormatNumber(100000.0) == "100000");
    CHECK(FormatNumber(-12345.6789) == "-12345.6789");
    CHECK(FormatNumber(0.00025) == "0.00025");
    CHECK(FormatNumber(1e20) == "1e+20");
    CHECK(FormatNumber(1e-9) == "1e-09");
}

TEST_CASE("A group inside a group of the same kind keeps its parentheses", "[query_format]")
{
    for (const std::string query : {"a:1 AND (b:2 AND c:3)", "a:1 OR (b:2 OR c:3)", "(a:1 AND b:2) AND c:3"})
    {
        CAPTURE(query);
        const auto parsed = ParseQuery(query);
        REQUIRE(parsed.has_value());
        const std::string formatted = FormatExpression(*parsed);
        CAPTURE(formatted);
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        CHECK(*parsed == *reparsed);
    }
}

TEST_CASE("A numeric range is formatted as an IN range", "[query_format]")
{
    const auto parsed = ParseOrFail("latency in [10..100]");
    const std::string out = FormatExpression(parsed);
    // Lowercase keywords parse, and the formatter writes them in uppercase.
    CHECK(out.contains("IN ["));
    CHECK(out.contains(".."));
}

/**
 * A list of both boolean values has to parse back as a boolean condition. As an enumeration it would match no row of a
 * boolean column.
 */
TEST_CASE("A boolean list survives formatting and parsing", "[query_format]")
{
    FilterExpression source;
    const FilterCondition rule{.columnKeys = {"succeeded"}, .test = BooleanCondition{}};
    source.node = FilterExpression::Leaf{rule};

    const std::string formatted = FormatExpression(source);
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(source == *reparsed);
}

/**
 * A time just before the epoch has a negative fraction of a second. The formatter has to borrow a whole second rather
 * than truncate toward zero.
 */
TEST_CASE("A negative time below one second is formatted in the second before the epoch", "[query_format]")
{
    // The leaf is built by hand, with a begin just below zero.
    FilterExpression source;
    const FilterCondition rule{.columnKeys = {"ts"}, .test = TimeCondition{.begin = -500'000, .end = {}}};
    source.node = FilterExpression::Leaf{rule};

    const std::string formatted = FormatExpression(source);
    // Half a second before the epoch is in the last second of 1969.
    CHECK(formatted.contains("1969-12-31T23:59:59.500000Z"));
    CHECK_FALSE(formatted.contains("1970-01-01T00:00:00.500000Z"));

    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(source == *reparsed);
}

/**
 * The filter that matches everything has no syntax of its own, so it is written as an empty string, which parses back
 * to it.
 */
TEST_CASE("The filter that matches everything is formatted as an empty string", "[query_format]")
{
    const FilterExpression matchAll{};
    REQUIRE(AcceptsEverything(matchAll));

    const std::string formatted = FormatExpression(matchAll);
    CHECK(formatted.empty());

    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(AcceptsEverything(*reparsed));
}

/**
 * The C time functions of some platforms refuse times long before the epoch. The formatter does the calendar arithmetic
 * itself, the inverse of what the parser does.
 */
TEST_CASE("Times before the epoch survive formatting and parsing", "[query_format]")
{
    struct Case
    {
        std::int64_t micros;
        std::string_view expectedIso;
    };
    // Times further and further before the epoch, over a leap day and over 1900, which is not a leap year.
    const std::array<Case, 5> cases{
        Case{.micros = -43'200'000'001, .expectedIso = "1969-12-31T11:59:59.999999Z"},
        Case{.micros = -86'400'000'000, .expectedIso = "1969-12-31T00:00:00.000000Z"},
        Case{.micros = -31'536'000'000'000, .expectedIso = "1969-01-01T00:00:00.000000Z"},
        Case{.micros = -2'208'988'800'000'000, .expectedIso = "1900-01-01T00:00:00.000000Z"},
        Case{.micros = 951'782'400'000'000, .expectedIso = "2000-02-29T00:00:00.000000Z"},
    };
    for (const auto &c : cases)
    {
        CAPTURE(c.micros);
        FilterExpression source;
        const FilterCondition rule{.columnKeys = {"ts"}, .test = TimeCondition{.begin = c.micros, .end = {}}};
        source.node = FilterExpression::Leaf{rule};

        const std::string formatted = FormatExpression(source);
        CAPTURE(formatted);
        CHECK(formatted.contains(c.expectedIso));
        CHECK_FALSE(formatted.contains("epoch_micros"));

        // The printed form parses back to the same tree.
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        CHECK(source == *reparsed);
    }
}

/**
 * The application wraps a tree with an OR or a NOT at its root in an AND. Formatting that wrapper would add parentheses
 * that grow on every save.
 */
TEST_CASE("An AND with one child is not put in parentheses at the root", "[query_format]")
{
    SECTION("And([Or([...])]) renders without redundant parens")
    {
        // The wrapper is built by hand, because the parser does not give this shape.
        FilterExpression inner = ParseOrFail("service:auth OR level:error");
        std::vector<FilterExpression> children;
        children.push_back(std::move(inner));
        const FilterExpression wrapped = MakeAnd(std::move(children));

        const std::string formatted = FormatExpression(wrapped);
        CAPTURE(formatted);
        CHECK_FALSE(formatted.starts_with('('));
        CHECK_FALSE(formatted.ends_with(')'));
        CHECK(formatted.contains(" OR "));
    }
    SECTION("Semantic round-trip preserved")
    {
        // Leaving out the parentheses changes the text only.
        const auto original = ParseOrFail("service:auth OR level:error");
        std::vector<FilterExpression> children;
        children.push_back(original);
        const FilterExpression wrapped = MakeAnd(std::move(children));

        const std::string formatted = FormatExpression(wrapped);
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        // Parsing gives the OR without the wrapper, as the query a OR b does.
        CHECK(*reparsed == original);
    }
    SECTION("Multi-child And still uses `AND` separators")
    {
        const auto expr = ParseOrFail("service:auth AND level:error");
        const std::string formatted = FormatExpression(expr);
        CHECK(formatted.contains(" AND "));
    }
}

/**
 * A time outside the years 0 to 9999 has no ISO 8601 form. It is written as a marker with its microseconds, not as a
 * wrong date.
 */
TEST_CASE("A time far out of range is not formatted as the epoch", "[query_format]")
{
    FilterExpression source;
    // About 146 thousand years after the epoch.
    const FilterCondition rule{
        .columnKeys = {"ts"},
        .test = TimeCondition{.begin = std::numeric_limits<std::int64_t>::max() / 2, .end = {}},
    };
    source.node = FilterExpression::Leaf{rule};

    const std::string formatted = FormatExpression(source);
    CAPTURE(formatted);
    CHECK_FALSE(formatted.contains("1970-01-01T00:00:00.000000Z"));
    CHECK_FALSE(formatted.contains("0000-00-00T00:00:00"));
}

/** One section for each match kind, so that two kinds swapped in the formatter show up. */

TEST_CASE("Every string match kind survives formatting and parsing", "[query_format]")
{
    // Each kind has its own operator.
    SECTION("Contains")
    {
        const auto parsed = ParseOrFail("msg:hello");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains(":hello"));
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        CHECK(*reparsed == parsed);
    }
    SECTION("Exactly")
    {
        const auto parsed = ParseOrFail("svc=\"auth\"");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains("=\"auth\""));
    }
    SECTION("Wildcard")
    {
        const auto parsed = ParseOrFail("path%\"*.log\"");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains("%\"*.log\""));
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        CHECK(*reparsed == parsed);
    }
    SECTION("Regex with `/` escape")
    {
        // The pattern holds a slash, so the formatter has to escape it and the lexer takes the escape away again.
        const auto parsed = ParseOrFail("path ~ /etc\\/pass/");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains("\\/"));
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        CHECK(*reparsed == parsed);
    }
}

TEST_CASE("Numeric leaves are formatted by the bounds they have", "[query_format]")
{
    SECTION("equality -> `=N`")
    {
        const auto parsed = ParseOrFail("latency=42");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains("=42"));
    }
    SECTION("one-sided >= -> `>=N`")
    {
        const auto parsed = ParseOrFail("latency>=100");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains(">=100"));
    }
    SECTION("one-sided <= -> `<=N`")
    {
        const auto parsed = ParseOrFail("latency<=100");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains("<=100"));
    }
    SECTION("no-bounds numeric leaf renders as ` IN []`")
    {
        // A numeric leaf without a bound cannot come from the parser, only from a hand-edited configuration.
        FilterExpression expr;
        const FilterCondition rule{.columnKeys = {"latency"}, .test = NumberCondition{}};
        expr.node = FilterExpression::Leaf{rule};
        const std::string formatted = FormatExpression(expr);
        CHECK(formatted.contains(" IN []"));
    }
}

TEST_CASE("Time leaves are formatted by the bounds they have", "[query_format]")
{
    SECTION("one-sided lower bound")
    {
        const auto parsed = ParseOrFail("ts>=2024-01-02T00:00:00Z");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains(">="));
        CHECK(formatted.contains("2024-01-02"));
    }
    SECTION("one-sided upper bound")
    {
        const auto parsed = ParseOrFail("ts<=2024-01-02T00:00:00Z");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains("<="));
    }
    SECTION("no-bounds time leaf renders as ` IN []`")
    {
        FilterExpression expr;
        const FilterCondition rule{.columnKeys = {"ts"}, .test = TimeCondition{}};
        expr.node = FilterExpression::Leaf{rule};
        const std::string formatted = FormatExpression(expr);
        CHECK(formatted.contains(" IN []"));
    }
}

TEST_CASE("Boolean leaves are formatted by the values they select", "[query_format]")
{
    SECTION("=true and =false round-trip through the same leaf")
    {
        for (const std::string_view q : {"succeeded=true", "succeeded=false"})
        {
            CAPTURE(q);
            const auto parsed = ParseOrFail(q);
            const std::string formatted = FormatExpression(parsed);
            const auto reparsed = ParseQuery(formatted);
            REQUIRE(reparsed.has_value());
            CHECK(*reparsed == parsed);
        }
    }
    SECTION("boolean leaf with no bool value renders as ` IN []`")
    {
        // Neither value selected gives an empty list, which the parser refuses but a hand-edited configuration can
        // hold.
        FilterExpression expr;
        const FilterCondition rule{
            .columnKeys = {"succeeded"},
            .test = BooleanCondition{.includeTrue = false, .includeFalse = false},
        };
        expr.node = FilterExpression::Leaf{rule};
        const std::string formatted = FormatExpression(expr);
        CHECK(formatted.contains(" IN []"));
    }
}

TEST_CASE("An enumeration leaf is formatted as an IN list", "[query_format]")
{
    const auto parsed = ParseOrFail("level in [Info, Warn, Error]");
    const std::string formatted = FormatExpression(parsed);
    CHECK(formatted.contains(" IN ["));
    CHECK(formatted.contains("Info"));
    CHECK(formatted.contains("Warn"));
    CHECK(formatted.contains("Error"));
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(*reparsed == parsed);
}

TEST_CASE("Exact values are formatted as exact text tests", "[query_format]")
{
    // An IN list would select every spelling of the level.
    const auto formatted = [](std::vector<std::string> values) {
        const FilterCondition rule{
            .columnKeys = {"level"},
            .test = EnumerationCondition{.values = std::move(values), .exactValues = true},
        };
        FilterExpression::Not negated;
        negated.child = std::make_unique<FilterExpression>(FilterExpression{FilterExpression::Leaf{rule}});
        return FormatExpression(FilterExpression{std::move(negated)});
    };
    CHECK(formatted({"info"}) == FormatExpression(ParseOrFail("NOT level=\"info\"")));
    CHECK(formatted({"info", "http"}) == FormatExpression(ParseOrFail("NOT (level=\"info\" OR level=\"http\")")));
}

TEST_CASE("An OR inside an AND is put in parentheses", "[query_format]")
{
    // OR binds less tightly than AND, so an OR under an AND needs its parentheses.
    const auto parsed = ParseOrFail("service:auth AND (level:error OR level:warn)");
    const std::string formatted = FormatExpression(parsed);
    CAPTURE(formatted);
    // Without them the query would mean something else.
    CHECK(formatted.contains('('));
    CHECK(formatted.contains(')'));
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(*reparsed == parsed);
}

TEST_CASE("An AND under a NOT is put in parentheses", "[query_format]")
{
    // NOT binds more tightly than AND, so an AND under a NOT needs parentheses or only its first part would be negated.
    const auto parsed = ParseOrFail("NOT (service:auth AND level:error)");
    const std::string formatted = FormatExpression(parsed);
    CAPTURE(formatted);
    CHECK(formatted.contains('('));
    CHECK(formatted.contains(')'));
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(*reparsed == parsed);
}

TEST_CASE("A nested empty OR is formatted as ()", "[query_format]")
{
    // An empty OR cannot be written in the grammar, but the application can put one inside an AND.
    FilterExpression expr;
    std::vector<FilterExpression> children;
    children.emplace_back(); // default = empty And, will render as "*"
    // The empty OR is inside an AND, so that it is not at the root.
    FilterExpression innerOr;
    innerOr.node = FilterExpression::Or{};
    std::vector<FilterExpression> outerChildren;
    outerChildren.push_back(std::move(innerOr));
    outerChildren.push_back(ParseOrFail("service:auth"));
    expr.node = FilterExpression::And{std::move(outerChildren)};
    const std::string formatted = FormatExpression(expr);
    CAPTURE(formatted);
    CHECK(formatted.contains("()"));
}

TEST_CASE("A NOT without a child is formatted as NOT ()", "[query_format]")
{
    // The parser always gives a NOT a child, but a hand-edited configuration may not.
    FilterExpression expr;
    expr.node = FilterExpression::Not{};
    const std::string formatted = FormatExpression(expr);
    CAPTURE(formatted);
    CHECK(formatted.contains("NOT"));
    CHECK(formatted.contains("()"));
}

TEST_CASE("Quotes, backslashes and control characters survive formatting", "[query_format]")
{
    for (const std::string special : {"a\"b", "a\\b", "a\nb", "a\rb", "a\tb", "\"\\\n\r\t"})
    {
        CAPTURE(special);
        const FilterExpression source = MakeLeaf(
            FilterCondition{
                .columnKeys = {special},
                .test = TextCondition{.match = TextMatch::Exactly, .pattern = special},
            }
        );
        const std::string formatted = FormatExpression(source);
        CAPTURE(formatted);
        const auto parsed = ParseQuery(formatted);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == source);
    }
}
