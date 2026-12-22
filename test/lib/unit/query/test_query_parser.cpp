#include <loglib/query/internal/query_lexer.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/config/filter_expression.hpp>
#include <loglib/query/query_format.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{
/** Parses a query with UTC as the zone for timestamps without an offset. Zone tests pass their own. */
std::expected<FilterExpression, ValidationError> ParseQuery(std::string_view input)
{
    return ParseQuery(input, TimeZoneContext{});
}
/** The position of every token of a query. */
std::vector<std::size_t> TokenOffsets(std::string_view query)
{
    namespace lexer = loglib::internal::query;
    lexer::Lexer tokens(query);
    std::vector<std::size_t> offsets;
    bool regexNext = false;
    for (;;)
    {
        // Only the token after a tilde is read as a regex literal, as the parser does.
        const auto token = regexNext ? tokens.NextRegex() : tokens.Next();
        REQUIRE(token.has_value());
        if (token->kind == lexer::TokenKind::End)
        {
            return offsets;
        }
        offsets.push_back(token->offset);
        regexNext = token->kind == lexer::TokenKind::Tilde;
    }
}

} // namespace

namespace
{

/** The leaf of an expression, or nullptr when its root is not a leaf. */
const FilterCondition *AsLeaf(const FilterExpression &expr)
{
    const auto *leaf = std::get_if<FilterExpression::Leaf>(&expr.node);
    return (leaf != nullptr) ? &leaf->condition : nullptr;
}

/** The test of a leaf, which must be of the given kind. */
template <class Test> const Test &As(const FilterCondition *leaf)
{
    const auto *test = std::get_if<Test>(&leaf->test);
    REQUIRE(test != nullptr);
    return *test;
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

TEST_CASE("An empty query matches everything", "[query_parser]")
{
    const auto parsed = ParseQuery("");
    REQUIRE(parsed.has_value());
    CHECK(AcceptsEverything(*parsed));
    const auto whitespaceOnly = ParseQuery("   \t\n");
    REQUIRE(whitespaceOnly.has_value());
    CHECK(AcceptsEverything(*whitespaceOnly));
}

TEST_CASE("A colon gives a contains test on text", "[query_parser]")
{
    const auto expr = ParseOrFail("service:auth");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(std::holds_alternative<TextCondition>(leaf->test));
    CHECK(As<TextCondition>(leaf).match == TextMatch::Contains);
    REQUIRE(leaf->columnKeys.size() == 1);
    CHECK(leaf->columnKeys.front() == "service");
    CHECK(As<TextCondition>(leaf).pattern == "auth");
}

TEST_CASE("An exact text match needs a quoted value", "[query_parser]")
{
    const auto expr = ParseOrFail("service=\"auth\"");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(std::holds_alternative<TextCondition>(leaf->test));
    CHECK(As<TextCondition>(leaf).match == TextMatch::Exactly);
    CHECK(As<TextCondition>(leaf).pattern == "auth");
}

TEST_CASE("A regex match takes a pattern between slashes", "[query_parser]")
{
    const auto expr = ParseOrFail("msg ~ /err(or)?/");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(std::holds_alternative<TextCondition>(leaf->test));
    CHECK(As<TextCondition>(leaf).match == TextMatch::RegularExpression);
    CHECK(As<TextCondition>(leaf).pattern == "err(or)?");
}

TEST_CASE("A percent sign gives a wildcard match", "[query_parser]")
{
    const auto expr = ParseOrFail("path%\"*.log\"");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(As<TextCondition>(leaf).match == TextMatch::Wildcard);
    CHECK(As<TextCondition>(leaf).pattern == "*.log");
}

TEST_CASE("An equals sign with a number gives numeric equality", "[query_parser]")
{
    const auto expr = ParseOrFail("latency=42");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<NumberCondition>(leaf).min.has_value());
    REQUIRE(As<NumberCondition>(leaf).max.has_value());
    CHECK(*As<NumberCondition>(leaf).min == 42.0);
    CHECK(*As<NumberCondition>(leaf).max == 42.0);
}

TEST_CASE("One-sided comparisons give a numeric range with one bound", "[query_parser]")
{
    SECTION(">= is inclusive")
    {
        const auto expr = ParseOrFail("latency >= 100");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<NumberCondition>(leaf).min.has_value());
        CHECK(*As<NumberCondition>(leaf).min == 100.0);
        CHECK_FALSE(As<NumberCondition>(leaf).max.has_value());
    }
    SECTION("> is strict (ULP-adjacent)")
    {
        const auto expr = ParseOrFail("latency > 100");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<NumberCondition>(leaf).min.has_value());
        CHECK(*As<NumberCondition>(leaf).min > 100.0);
    }
    SECTION("<= is inclusive")
    {
        const auto expr = ParseOrFail("latency <= 100");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<NumberCondition>(leaf).max.has_value());
        CHECK(*As<NumberCondition>(leaf).max == 100.0);
    }
}

TEST_CASE("An equals sign with true or false gives a boolean condition", "[query_parser]")
{
    const auto expr = ParseOrFail("succeeded=true");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(As<BooleanCondition>(leaf) == BooleanCondition{.includeTrue = true, .includeFalse = false});
}

TEST_CASE("An IN list gives an enumeration condition", "[query_parser]")
{
    const auto expr = ParseOrFail("level in [Info, Warn, Error]");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(std::holds_alternative<EnumerationCondition>(leaf->test));
    REQUIRE(As<EnumerationCondition>(leaf).values.size() == 3);
    CHECK(As<EnumerationCondition>(leaf).values[0] == "Info");
    CHECK(As<EnumerationCondition>(leaf).values[1] == "Warn");
    CHECK(As<EnumerationCondition>(leaf).values[2] == "Error");
}

TEST_CASE("A range with two bounds gives a minimum and a maximum", "[query_parser]")
{
    const auto expr = ParseOrFail("latency in [10..100]");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<NumberCondition>(leaf).min.has_value());
    REQUIRE(As<NumberCondition>(leaf).max.has_value());
    CHECK(*As<NumberCondition>(leaf).min == 10.0);
    CHECK(*As<NumberCondition>(leaf).max == 100.0);
}

TEST_CASE("A numeric range can be open on either side", "[query_parser]")
{
    SECTION("open lower bound")
    {
        const auto expr = ParseOrFail("latency in [..100]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK_FALSE(As<NumberCondition>(leaf).min.has_value());
        REQUIRE(As<NumberCondition>(leaf).max.has_value());
        CHECK(*As<NumberCondition>(leaf).max == 100.0);
    }
    SECTION("open upper bound")
    {
        const auto expr = ParseOrFail("latency in [10..]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<NumberCondition>(leaf).min.has_value());
        CHECK(*As<NumberCondition>(leaf).min == 10.0);
        CHECK_FALSE(As<NumberCondition>(leaf).max.has_value());
    }
}

TEST_CASE("ISO 8601 literals in a range give a time range", "[query_parser]")
{
    const auto expr = ParseOrFail("ts in [2024-01-02T03:04:05Z..2024-01-03T00:00:00Z]");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<TimeCondition>(leaf).begin.has_value());
    REQUIRE(As<TimeCondition>(leaf).end.has_value());
    // Sanity: begin < end and both are non-negative.
    CHECK(*As<TimeCondition>(leaf).begin > 0);
    CHECK(*As<TimeCondition>(leaf).end > *As<TimeCondition>(leaf).begin);
}

TEST_CASE("A comparison with an ISO 8601 literal gives a time bound", "[query_parser]")
{
    const auto expr = ParseOrFail("ts >= 2024-01-02T00:00:00Z");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<TimeCondition>(leaf).begin.has_value());
    CHECK(*As<TimeCondition>(leaf).begin > 0);
}

TEST_CASE("NOT binds tighter than AND, and AND tighter than OR", "[query_parser]")
{
    // a AND b OR c is (a AND b) OR c.
    const auto expr = ParseOrFail("service:auth AND level:error OR path:api");
    const auto *orNode = std::get_if<FilterExpression::Or>(&expr.node);
    REQUIRE(orNode != nullptr);
    REQUIRE(orNode->children.size() == 2);
    const auto *inner = std::get_if<FilterExpression::And>(&orNode->children.front().node);
    REQUIRE(inner != nullptr);
    CHECK(inner->children.size() == 2);
}

TEST_CASE("Conditions side by side are joined by AND", "[query_parser]")
{
    const auto expr = ParseOrFail("service:auth level:error");
    const auto *andNode = std::get_if<FilterExpression::And>(&expr.node);
    REQUIRE(andNode != nullptr);
    REQUIRE(andNode->children.size() == 2);
}

TEST_CASE("NOT wraps a leaf", "[query_parser]")
{
    const auto expr = ParseOrFail("NOT service:auth");
    const auto *notNode = std::get_if<FilterExpression::Not>(&expr.node);
    REQUIRE(notNode != nullptr);
    REQUIRE(notNode->child != nullptr);
    CHECK(AsLeaf(*notNode->child) != nullptr);
}

TEST_CASE("Parentheses override the precedence", "[query_parser]")
{
    // The parentheses put the OR under the AND.
    const auto expr = ParseOrFail("service:auth AND (level:error OR level:warn)");
    const auto *andNode = std::get_if<FilterExpression::And>(&expr.node);
    REQUIRE(andNode != nullptr);
    REQUIRE(andNode->children.size() == 2);
    const auto *orNode = std::get_if<FilterExpression::Or>(&andNode->children[1].node);
    REQUIRE(orNode != nullptr);
    CHECK(orNode->children.size() == 2);
}

TEST_CASE("The symbols &&, || and ! work as AND, OR and NOT", "[query_parser]")
{
    const auto expr = ParseOrFail("service:auth && !(level:info) || path:api");
    const auto *orNode = std::get_if<FilterExpression::Or>(&expr.node);
    REQUIRE(orNode != nullptr);
    REQUIRE(orNode->children.size() == 2);
}

TEST_CASE("A quoted column name keeps its spaces", "[query_parser]")
{
    const auto expr = ParseOrFail(R"("span id":"abc def")");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(leaf->columnKeys.size() == 1);
    CHECK(leaf->columnKeys.front() == "span id");
    CHECK(As<TextCondition>(leaf).pattern == "abc def");
}

TEST_CASE("A parse error carries the position of the problem", "[query_parser]")
{
    SECTION("missing operator")
    {
        const auto parsed = ParseQuery("service");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().offset > 0);
    }
    SECTION("unterminated string")
    {
        const auto parsed = ParseQuery("service:\"unterm");
        REQUIRE_FALSE(parsed.has_value());
    }
    SECTION("unterminated regex")
    {
        const auto parsed = ParseQuery("service ~ /unterm");
        REQUIRE_FALSE(parsed.has_value());
    }
    SECTION("trailing tokens")
    {
        const auto parsed = ParseQuery("service:auth junk");
        // Two conditions side by side are joined by AND, but junk has no operator and so is no condition.
        REQUIRE_FALSE(parsed.has_value());
    }
}

/**
 * The formatter writes a list of both values for a boolean condition. As an enumeration it would match no row of a
 * boolean column.
 */
TEST_CASE("An IN list of booleans gives a boolean condition", "[query_parser]")
{
    SECTION("both values")
    {
        const auto expr = ParseOrFail("succeeded in [true, false]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<BooleanCondition>(leaf) == BooleanCondition{.includeTrue = true, .includeFalse = true});
    }
    SECTION("single true")
    {
        const auto expr = ParseOrFail("succeeded in [true]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<BooleanCondition>(leaf) == BooleanCondition{.includeTrue = true, .includeFalse = false});
    }
    SECTION("boolean words are read in any case")
    {
        const auto expr = ParseOrFail("succeeded in [True, FALSE]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<BooleanCondition>(leaf) == BooleanCondition{.includeTrue = true, .includeFalse = true});
    }
    SECTION("repeated and reordered values keep the printed form")
    {
        // A boolean list is a set, so a repeated or reordered value changes nothing.
        const auto repeatedExpr = ParseOrFail("level IN [false,false ]");
        const FilterCondition *repeated = AsLeaf(repeatedExpr);
        REQUIRE(repeated != nullptr);
        CHECK(As<BooleanCondition>(repeated) == BooleanCondition{.includeTrue = false, .includeFalse = true});
        const auto reorderedExpr = ParseOrFail("level IN [false, true, false]");
        const FilterCondition *reordered = AsLeaf(reorderedExpr);
        REQUIRE(reordered != nullptr);
        CHECK(As<BooleanCondition>(reordered) == BooleanCondition{.includeTrue = true, .includeFalse = true});
    }
    SECTION("mixed list stays Enumeration")
    {
        // A list that mixes a boolean with a text is an enumeration.
        const auto expr = ParseOrFail("field in [true, \"yes\"]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(std::holds_alternative<EnumerationCondition>(leaf->test));
    }
}

/** The lexer refuses the number, so the error points at the exponent and not at the whole token. */
TEST_CASE("A number with an exponent and no digits is an error at the e", "[query_parser]")
{
    SECTION("bare `1e`")
    {
        const auto parsed = ParseQuery("latency=1e");
        REQUIRE_FALSE(parsed.has_value());
        // The offset of the e, counted from 0.
        CHECK(parsed.error().offset == 9);
        CHECK(parsed.error().message.contains("exponent"));
    }
    SECTION("signed `1e+` and `1e-` both fail")
    {
        for (const std::string_view q : {"latency=1e+", "latency=1e-"})
        {
            CAPTURE(q);
            const auto parsed = ParseQuery(q);
            REQUIRE_FALSE(parsed.has_value());
        }
    }
    SECTION("valid `1e2` still parses")
    {
        const auto parsed = ParseQuery("latency=1e2");
        REQUIRE(parsed.has_value());
    }
}

/**
 * The calendar arithmetic would roll a month of 13 into the next year, so each field is checked and a typo is an error
 * rather than a wrong filter.
 */
TEST_CASE("A calendar field out of range is a parse error", "[query_parser]")
{
    SECTION("rejected")
    {
        const std::array<std::string_view, 7> queries{
            "ts >= 2024-13-01T00:00:00Z", // month 13
            "ts >= 2024-00-01T00:00:00Z", // month 0
            "ts >= 2024-01-32T00:00:00Z", // day 32
            "ts >= 2024-01-00T00:00:00Z", // day 0
            "ts >= 2023-02-29T00:00:00Z", // 2023 is not a leap year
            "ts >= 2024-01-01T25:00:00Z", // hour 25
            "ts >= 2024-01-01T00:61:00Z", // minute 61
        };
        for (const auto &q : queries)
        {
            CAPTURE(q);
            // A time that is refused is tried as a number, which fails too. No time condition may come out.
            const auto parsed = ParseQuery(q);
            CHECK_FALSE(parsed.has_value());
        }
    }
    SECTION("genuine leap day still parses")
    {
        const auto expr = ParseOrFail("ts >= 2024-02-29T00:00:00Z");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<TimeCondition>(leaf).begin.has_value());
    }
}

/** ISO 8601 allows 24:00:00 as the end of a day. Any later time in hour 24 would silently roll into the next day. */
TEST_CASE("Hour 24 is accepted only as midnight", "[query_parser]")
{
    SECTION("24:00:00 accepted as end-of-day spelling")
    {
        // The end of the first of January is midnight of the second.
        const auto expr = ParseOrFail("ts >= 2024-01-01T24:00:00Z");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<TimeCondition>(leaf).begin.has_value());
        // The same instant written the usual way.
        const auto reference = ParseOrFail("ts >= 2024-01-02T00:00:00Z");
        const FilterCondition *refLeaf = AsLeaf(reference);
        REQUIRE(refLeaf != nullptr);
        REQUIRE(As<TimeCondition>(refLeaf).begin.has_value());
        CHECK(*As<TimeCondition>(leaf).begin == *As<TimeCondition>(refLeaf).begin);
    }
    SECTION("24:xx:yy with non-zero minute/second/fraction rejected")
    {
        const std::array<std::string_view, 4> queries{
            "ts >= 2024-01-01T24:00:01Z",   // second != 0
            "ts >= 2024-01-01T24:01:00Z",   // minute != 0
            "ts >= 2024-01-01T24:59:59Z",   // both
            "ts >= 2024-01-01T24:00:00.5Z", // fractional != 0
        };
        for (const auto &q : queries)
        {
            CAPTURE(q);
            const auto parsed = ParseQuery(q);
            CHECK_FALSE(parsed.has_value());
        }
    }
}

/**
 * A range of one time and one number has no meaning, and dropping one of the bounds would change the filter without a
 * word.
 */
TEST_CASE("A range that mixes a time and a number is an error", "[query_parser]")
{
    SECTION("timestamp then number")
    {
        const auto parsed = ParseQuery("latency in [2024-01-01T00:00:00Z..42]");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("numeric or both"));
    }
    SECTION("number then timestamp")
    {
        const auto parsed = ParseQuery("latency in [42..2024-01-01T00:00:00Z]");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("numeric or both"));
    }
    SECTION("both timestamps still parse")
    {
        const auto parsed = ParseQuery("ts in [2024-01-01T00:00:00Z..2024-02-01T00:00:00Z]");
        REQUIRE(parsed.has_value());
    }
    SECTION("both numeric still parse")
    {
        const auto parsed = ParseQuery("latency in [10..100]");
        REQUIRE(parsed.has_value());
    }
}

/**
 * A list without a value would give a condition that tests nothing and so matches every row, and a reversed range can
 * match no row. Both are reported instead.
 */
TEST_CASE("An IN list without a value and a reversed range are errors", "[query_parser]")
{
    SECTION("empty list")
    {
        const auto parsed = ParseQuery("level in []");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("empty"));
        // The position of the closing bracket.
        CHECK(parsed.error().offset == 10);
    }
    SECTION("range with neither bound")
    {
        const auto parsed = ParseQuery("latency in [..]");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("bound"));
    }
    SECTION("inverted numeric range")
    {
        const auto parsed = ParseQuery("latency in [100..10]");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("below the lower bound"));
    }
    SECTION("inverted time range")
    {
        const auto parsed = ParseQuery("ts in [2024-02-01T00:00:00Z..2024-01-01T00:00:00Z]");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("below the lower bound"));
    }
    SECTION("time range that ends before the epoch")
    {
        for (const std::string_view q : {
                 "ts in [1960-01-01T00:00:00Z..1969-12-31T00:00:00Z]",
                 "ts in [..1969-12-31T00:00:00Z]",
                 "ts in [1969-12-31T00:00:00Z]",
                 "ts < 1969-12-31T00:00:00Z",
                 "ts <= 1969-12-31T00:00:00Z",
             })
        {
            CAPTURE(q);
            const auto parsed = ParseQuery(q);
            REQUIRE_FALSE(parsed.has_value());
            CHECK(parsed.error().message.contains("before the epoch"));
        }
        CHECK(ParseQuery("ts in [1960-01-01T00:00:00Z..1970-01-02T00:00:00Z]").has_value());
        CHECK(ParseQuery("ts >= 1960-01-01T00:00:00Z").has_value());
    }
    SECTION("single-sided and equal-bound ranges still parse")
    {
        for (const std::string_view q : {"latency in [10..]", "latency in [..100]", "latency in [10..10]"})
        {
            CAPTURE(q);
            const auto parsed = ParseQuery(q);
            CHECK(parsed.has_value());
        }
    }
}

/** An offset of hours with a colon needs its two digits of minutes. */
TEST_CASE("A time zone that ends in a colon is rejected", "[query_parser]")
{
    SECTION("`+00:` fails")
    {
        const auto parsed = ParseQuery("ts>=2024-01-01T00:00:00+00:");
        CHECK_FALSE(parsed.has_value());
    }
    SECTION("`+00:0` fails")
    {
        const auto parsed = ParseQuery("ts>=2024-01-01T00:00:00+00:0");
        CHECK_FALSE(parsed.has_value());
    }
    SECTION("`+00:00` and `+0000` and `+00` still parse")
    {
        for (const std::string_view q :
             {"ts>=2024-01-01T00:00:00+00:00", "ts>=2024-01-01T00:00:00+0000", "ts>=2024-01-01T00:00:00+00"})
        {
            CAPTURE(q);
            CHECK(ParseQuery(q).has_value());
        }
    }
}

/**
 * An IN list is matched as text in an enumeration column, which a numeric column is not. One number is therefore an
 * equality.
 */
TEST_CASE("A numeric IN list with one value becomes an equality", "[query_parser]")
{
    SECTION("numeric single-item list")
    {
        const auto expr = ParseOrFail("latency in [42]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<NumberCondition>(leaf).min.has_value());
        REQUIRE(As<NumberCondition>(leaf).max.has_value());
        CHECK(*As<NumberCondition>(leaf).min == 42.0);
        CHECK(*As<NumberCondition>(leaf).max == 42.0);
    }
    SECTION("timestamp single-item list")
    {
        const auto expr = ParseOrFail("ts in [2024-01-01T00:00:00Z]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<TimeCondition>(leaf).begin.has_value());
        REQUIRE(As<TimeCondition>(leaf).end.has_value());
        CHECK(*As<TimeCondition>(leaf).begin == *As<TimeCondition>(leaf).end);
    }
    SECTION("multi-item numeric list stays Enumeration")
    {
        // Several values stay a list.
        const auto expr = ParseOrFail("latency in [1, 2]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(std::holds_alternative<EnumerationCondition>(leaf->test));
        CHECK(As<EnumerationCondition>(leaf).values.size() == 2);
    }
    SECTION("string single-item list stays Enumeration")
    {
        const auto expr = ParseOrFail("service in [auth]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(std::holds_alternative<EnumerationCondition>(leaf->test));
        REQUIRE(As<EnumerationCondition>(leaf).values.size() == 1);
        CHECK(As<EnumerationCondition>(leaf).values.front() == "auth");
    }
}

/** column NOT IN [...] is short for NOT (column IN [...]). */
TEST_CASE("NOT IN wraps the IN leaf in a NOT", "[query_parser]")
{
    const auto expr = ParseOrFail("level not in [Debug, Trace]");
    const auto *notNode = std::get_if<FilterExpression::Not>(&expr.node);
    REQUIRE(notNode != nullptr);
    REQUIRE(notNode->child != nullptr);
    const FilterCondition *inner = AsLeaf(*notNode->child);
    REQUIRE(inner != nullptr);
    CHECK(std::holds_alternative<EnumerationCondition>(inner->test));
    CHECK(As<EnumerationCondition>(inner).values.size() == 2);

    // NOT after a column needs IN.
    const auto bad = ParseQuery("level not error");
    CHECK_FALSE(bad.has_value());
}

TEST_CASE("The operators < and > give exclusive numeric bounds", "[query_parser]")
{
    // < and > leave the bound itself out, unlike <= and >=.
    SECTION("< is strict (below the inclusive bound)")
    {
        const auto expr = ParseOrFail("latency < 100");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<NumberCondition>(leaf).max.has_value());
        CHECK(*As<NumberCondition>(leaf).max < 100.0);
        CHECK_FALSE(As<NumberCondition>(leaf).min.has_value());
    }
    SECTION("< inherits the value from `<=` by one ULP")
    {
        const auto strict = ParseOrFail("latency < 100");
        const auto inclusive = ParseOrFail("latency <= 100");
        const FilterCondition *strictLeaf = AsLeaf(strict);
        const FilterCondition *inclusiveLeaf = AsLeaf(inclusive);
        REQUIRE(strictLeaf != nullptr);
        REQUIRE(inclusiveLeaf != nullptr);
        REQUIRE(As<NumberCondition>(strictLeaf).max.has_value());
        REQUIRE(As<NumberCondition>(inclusiveLeaf).max.has_value());
        CHECK(*As<NumberCondition>(strictLeaf).max < *As<NumberCondition>(inclusiveLeaf).max);
    }
    SECTION("> inherits the value from `>=` by one ULP")
    {
        const auto strict = ParseOrFail("latency > 100");
        const auto inclusive = ParseOrFail("latency >= 100");
        const FilterCondition *strictLeaf = AsLeaf(strict);
        const FilterCondition *inclusiveLeaf = AsLeaf(inclusive);
        REQUIRE(strictLeaf != nullptr);
        REQUIRE(inclusiveLeaf != nullptr);
        REQUIRE(As<NumberCondition>(strictLeaf).min.has_value());
        REQUIRE(As<NumberCondition>(inclusiveLeaf).min.has_value());
        CHECK(*As<NumberCondition>(strictLeaf).min > *As<NumberCondition>(inclusiveLeaf).min);
    }
}

TEST_CASE("One-sided time comparisons give the matching bound", "[query_parser]")
{
    SECTION("<= is inclusive")
    {
        const auto expr = ParseOrFail("ts <= 2024-01-02T00:00:00Z");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<TimeCondition>(leaf).end.has_value());
        CHECK_FALSE(As<TimeCondition>(leaf).begin.has_value());
    }
    SECTION("< shifts the end bound one microsecond earlier than `<=`")
    {
        const auto strict = ParseOrFail("ts < 2024-01-02T00:00:00Z");
        const auto inclusive = ParseOrFail("ts <= 2024-01-02T00:00:00Z");
        const FilterCondition *strictLeaf = AsLeaf(strict);
        const FilterCondition *inclusiveLeaf = AsLeaf(inclusive);
        REQUIRE(strictLeaf != nullptr);
        REQUIRE(inclusiveLeaf != nullptr);
        REQUIRE(As<TimeCondition>(strictLeaf).end.has_value());
        REQUIRE(As<TimeCondition>(inclusiveLeaf).end.has_value());
        CHECK(*As<TimeCondition>(strictLeaf).end == *As<TimeCondition>(inclusiveLeaf).end - 1);
    }
    SECTION("> shifts the begin bound one microsecond later than `>=`")
    {
        const auto strict = ParseOrFail("ts > 2024-01-02T00:00:00Z");
        const auto inclusive = ParseOrFail("ts >= 2024-01-02T00:00:00Z");
        const FilterCondition *strictLeaf = AsLeaf(strict);
        const FilterCondition *inclusiveLeaf = AsLeaf(inclusive);
        REQUIRE(strictLeaf != nullptr);
        REQUIRE(inclusiveLeaf != nullptr);
        REQUIRE(As<TimeCondition>(strictLeaf).begin.has_value());
        REQUIRE(As<TimeCondition>(inclusiveLeaf).begin.has_value());
        CHECK(*As<TimeCondition>(strictLeaf).begin == *As<TimeCondition>(inclusiveLeaf).begin + 1);
    }
}

TEST_CASE("Comparisons accept numbers with a sign", "[query_parser]")
{
    // A sign before a digit belongs to the number.
    SECTION("negative signed number")
    {
        const auto expr = ParseOrFail("delta > -1.5");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<NumberCondition>(leaf).min.has_value());
        CHECK(*As<NumberCondition>(leaf).min > -1.5);
    }
    SECTION("positive signed number")
    {
        const auto expr = ParseOrFail("delta >= +2");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<NumberCondition>(leaf).min.has_value());
        CHECK(*As<NumberCondition>(leaf).min == 2.0);
    }
    SECTION("scientific notation")
    {
        const auto expr = ParseOrFail("delta >= 1e2");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<NumberCondition>(leaf).min.has_value());
        CHECK(*As<NumberCondition>(leaf).min == 100.0);
    }
}

TEST_CASE("A percent sign without a pattern is a parse error", "[query_parser]")
{
    SECTION("bare `%` at EOI")
    {
        const auto parsed = ParseQuery("path%");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("wildcard"));
    }
    SECTION("`%` followed by an operator token")
    {
        const auto parsed = ParseQuery("path% >");
        REQUIRE_FALSE(parsed.has_value());
    }
}

TEST_CASE("A percent sign accepts a pattern without quotes", "[query_parser]")
{
    // The pattern of a wildcard may be quoted or a plain word.
    const auto expr = ParseOrFail("path% abc");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(As<TextCondition>(leaf).match == TextMatch::Wildcard);
    CHECK(As<TextCondition>(leaf).pattern == "abc");
}

TEST_CASE("A date without a time is accepted", "[query_parser]")
{
    // A date alone is midnight UTC of that day.
    const auto expr = ParseOrFail("ts >= 2024-01-02");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<TimeCondition>(leaf).begin.has_value());
    const auto reference = ParseOrFail("ts >= 2024-01-02T00:00:00Z");
    const FilterCondition *refLeaf = AsLeaf(reference);
    REQUIRE(refLeaf != nullptr);
    REQUIRE(As<TimeCondition>(refLeaf).begin.has_value());
    CHECK(*As<TimeCondition>(leaf).begin == *As<TimeCondition>(refLeaf).begin);
}

TEST_CASE("A space may separate the date and the time", "[query_parser]")
{
    // The formatter writes a T, but a space can be pasted in.
    const auto expr = ParseOrFail("ts >= 2024-01-02 03:04:05Z");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<TimeCondition>(leaf).begin.has_value());
}

TEST_CASE("A fraction of a second may follow a point or a comma", "[query_parser]")
{
    SECTION("dot separator")
    {
        const auto expr = ParseOrFail("ts >= 2024-01-02T00:00:00.5Z");
        REQUIRE(AsLeaf(expr) != nullptr);
    }
    SECTION("comma separator (ISO-8601 allows both)")
    {
        const auto expr = ParseOrFail("ts >= 2024-01-02T00:00:00,5Z");
        REQUIRE(AsLeaf(expr) != nullptr);
    }
    SECTION("trailing digits past microsecond precision are ignored, not rejected")
    {
        const auto expr = ParseOrFail("ts >= 2024-01-02T00:00:00.1234567890Z");
        REQUIRE(AsLeaf(expr) != nullptr);
    }
}

TEST_CASE("The forms of a time zone offset give the same instant", "[query_parser]")
{
    // Offsets written as +HH, +HHMM and +HH:MM give the same instant.
    const auto colonForm = ParseOrFail("ts >= 2024-01-02T00:00:00+01:30");
    const auto compactForm = ParseOrFail("ts >= 2024-01-02T00:00:00+0130");
    const FilterCondition *colonLeaf = AsLeaf(colonForm);
    const FilterCondition *compactLeaf = AsLeaf(compactForm);
    REQUIRE(colonLeaf != nullptr);
    REQUIRE(compactLeaf != nullptr);
    REQUIRE(As<TimeCondition>(colonLeaf).begin.has_value());
    REQUIRE(As<TimeCondition>(compactLeaf).begin.has_value());
    CHECK(*As<TimeCondition>(colonLeaf).begin == *As<TimeCondition>(compactLeaf).begin);
}

TEST_CASE("A malformed time of day is rejected", "[query_parser]")
{
    for (const std::string_view q : {
             "ts >= 2024-01-02T25:00:00Z", // hour 25
             "ts >= 2024-01-02T00:1:00Z",  // 1-digit minute
         })
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        CHECK_FALSE(parsed.has_value());
    }
}

TEST_CASE("An equals sign accepts quoted and unquoted values", "[query_parser]")
{
    SECTION("bareword ident -> String Exactly")
    {
        // A plain word is as good as a quoted one.
        const auto expr = ParseOrFail("service=auth");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(std::holds_alternative<TextCondition>(leaf->test));
        CHECK(As<TextCondition>(leaf).match == TextMatch::Exactly);
        CHECK(As<TextCondition>(leaf).pattern == "auth");
    }
    SECTION("`=false` becomes a Boolean leaf")
    {
        const auto expr = ParseOrFail("succeeded=false");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<BooleanCondition>(leaf) == BooleanCondition{.includeTrue = false, .includeFalse = true});
    }
    SECTION("no value after `=` errors")
    {
        const auto parsed = ParseQuery("service=");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("value after '='"));
    }
    SECTION("operator token after `=` errors")
    {
        const auto parsed = ParseQuery("service= (");
        REQUIRE_FALSE(parsed.has_value());
    }
}

TEST_CASE("A colon takes its value as text", "[query_parser]")
{
    SECTION("number payload becomes a String Contains")
    {
        // The colon searches for text, so this matches a latency that contains 42.
        const auto expr = ParseOrFail("latency:42");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(std::holds_alternative<TextCondition>(leaf->test));
        CHECK(As<TextCondition>(leaf).match == TextMatch::Contains);
        CHECK(As<TextCondition>(leaf).pattern == "42");
    }
    SECTION("true payload becomes a String Contains (not Boolean)")
    {
        // Only the equals sign reads true and false as booleans.
        const auto expr = ParseOrFail("state:true");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(std::holds_alternative<TextCondition>(leaf->test));
        CHECK(As<TextCondition>(leaf).match == TextMatch::Contains);
        CHECK(As<TextCondition>(leaf).pattern == "true");
    }
    SECTION("no value after `:` errors")
    {
        const auto parsed = ParseQuery("service:");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("value after ':'"));
    }
}

TEST_CASE("A column without an operator is an error", "[query_parser]")
{
    const auto parsed = ParseQuery("service");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("operator"));
}

TEST_CASE("An operator without a column is an error", "[query_parser]")
{
    // A condition starts with a column name.
    for (const std::string_view q : {"= value", ": value", "> 42", "in [a]"})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        CHECK_FALSE(parsed.has_value());
    }
}

TEST_CASE("A comparison without a value is an error", "[query_parser]")
{
    for (const std::string_view q : {"latency >", "latency <", "latency >=", "latency <="})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("comparison operator"));
    }
}

TEST_CASE("A comparison with a word that is not a number is an error", "[query_parser]")
{
    // The word is neither a time nor a number.
    const auto parsed = ParseQuery("latency > abc");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("number or ISO timestamp"));
}

TEST_CASE("IN without an opening bracket is an error", "[query_parser]")
{
    const auto parsed = ParseQuery("level in warn");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("'[' to open value list"));
}

TEST_CASE("An IN list that starts with something other than a value is an error", "[query_parser]")
{
    // Only a value, a closing bracket or a range may follow the opening bracket.
    for (const std::string_view q : {"level in [(a)]", "level in [>a]", "level in [=a]"})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        CHECK_FALSE(parsed.has_value());
    }
}

TEST_CASE("An IN list with a missing value after a comma is an error", "[query_parser]")
{
    // A value has to follow each comma.
    SECTION("trailing comma")
    {
        const auto parsed = ParseQuery("level in [a,]");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("value after ','"));
    }
    SECTION("non-value after comma")
    {
        const auto parsed = ParseQuery("level in [a, >]");
        REQUIRE_FALSE(parsed.has_value());
    }
}

TEST_CASE("An IN list without a closing bracket is an error", "[query_parser]")
{
    SECTION("value list unclosed")
    {
        const auto parsed = ParseQuery("level in [a, b");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("']' or ','"));
    }
    SECTION("range unclosed")
    {
        const auto parsed = ParseQuery("latency in [10..100");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("']'"));
    }
}

TEST_CASE("A range bound that is neither a number nor a time is an error", "[query_parser]")
{
    // The bounds are quoted, because a word without quotes may hold dots and would swallow the separator of the range.
    SECTION("lower bound")
    {
        const auto parsed = ParseQuery("latency in [\"abc\"..10]");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("lower bound"));
    }
    SECTION("upper bound")
    {
        const auto parsed = ParseQuery("latency in [10..\"def\"]");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("upper bound"));
    }
}

TEST_CASE("A time range with no lower bound parses", "[query_parser]")
{
    // A range may start with the separator.
    const auto expr = ParseOrFail("ts in [..2024-01-02T00:00:00Z]");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK_FALSE(As<TimeCondition>(leaf).begin.has_value());
    REQUIRE(As<TimeCondition>(leaf).end.has_value());
}

TEST_CASE("A numeric IN list with several values stays an enumeration", "[query_parser]")
{
    // Only a list with one value becomes an equality.
    const auto expr = ParseOrFail("latency in [1, 2, 3]");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(std::holds_alternative<EnumerationCondition>(leaf->test));
    CHECK(As<EnumerationCondition>(leaf).values.size() == 3);
}

TEST_CASE("NOT without IN after a column is an error", "[query_parser]")
{
    SECTION("NOT followed by a non-IN token")
    {
        const auto parsed = ParseQuery("level not error");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("'IN' after 'NOT'"));
    }
    SECTION("NOT at EOI")
    {
        const auto parsed = ParseQuery("level not");
        REQUIRE_FALSE(parsed.has_value());
    }
    SECTION("NOT IN without a bracket")
    {
        const auto parsed = ParseQuery("level not in Warn");
        REQUIRE_FALSE(parsed.has_value());
    }
}

TEST_CASE("Unbalanced parentheses are an error", "[query_parser]")
{
    SECTION("missing closing paren")
    {
        const auto parsed = ParseQuery("(service:auth");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("')'"));
    }
    SECTION("missing closing paren nested")
    {
        // The inner group closes and the outer one does not.
        const auto parsed = ParseQuery("((service:auth AND level:error)");
        REQUIRE_FALSE(parsed.has_value());
    }
    SECTION("stray closing paren after a leaf")
    {
        const auto parsed = ParseQuery("service:auth)");
        REQUIRE_FALSE(parsed.has_value());
    }
}

TEST_CASE("Tokens after a complete expression are an error", "[query_parser]")
{
    // The whole input has to be used.
    const auto parsed = ParseQuery("service:auth ]");
    REQUIRE_FALSE(parsed.has_value());
}

TEST_CASE("ParseQuery rejects excessive nesting instead of overflowing the stack", "[query_parser]")
{
    const auto nested = [](std::size_t depth) { return std::string(depth, '(') + "n>1" + std::string(depth, ')'); };
    CHECK(ParseQuery(nested(MAX_QUERY_NESTING), TimeZoneContext{}).has_value());
    CHECK_FALSE(ParseQuery(nested(MAX_QUERY_NESTING + 1), TimeZoneContext{}).has_value());
    CHECK_FALSE(ParseQuery(nested(200000), TimeZoneContext{}).has_value());

    std::string notChain;
    for (int i = 0; i < 200000; ++i)
    {
        notChain += "NOT ";
    }
    CHECK_FALSE(ParseQuery(notChain + "n>1", TimeZoneContext{}).has_value());
}

TEST_CASE("ParseQuery reads time bounds without a zone in the zone it is given", "[query_parser]")
{
    const auto tokyo = TimeZoneContext::Load(FindTestTzdata(), "Asia/Tokyo");
    const auto berlin = TimeZoneContext::Load(FindTestTzdata(), "Europe/Berlin");
    const auto bound = [](std::string_view text, const TimeZoneContext &zone) -> std::optional<std::int64_t> {
        const auto parsed = ParseQuery("ts IN [" + std::string(text) + "..]", zone);
        REQUIRE(parsed.has_value());
        return std::get<TimeCondition>(std::get<FilterExpression::Leaf>(parsed->node).condition.test).begin;
    };
    const auto utcBound = bound("2024-01-01T01:00:00Z", TimeZoneContext{});

    SECTION("A zone-less time is read in the given zone")
    {
        CHECK(bound("2024-01-01T10:00:00", tokyo) == utcBound);
        CHECK(bound("2024-01-01 10:00:00", tokyo) == utcBound);
    }

    SECTION("A time that names its zone ignores the given zone")
    {
        CHECK(bound("2024-01-01T01:00:00Z", tokyo) == utcBound);
        CHECK(bound("2024-01-01T10:00:00+09:00", berlin) == utcBound);
    }

    SECTION("The same text gives different bounds in different zones")
    {
        const auto inUtc = bound("2024-01-01T10:00:00", TimeZoneContext{});
        const auto inBerlin = bound("2024-01-01T10:00:00", berlin);
        const auto inTokyo = bound("2024-01-01T10:00:00", tokyo);
        REQUIRE(inUtc.has_value());
        REQUIRE(inBerlin.has_value());
        REQUIRE(inTokyo.has_value());
        constexpr std::int64_t HOUR_US = 3'600'000'000;
        CHECK(*inUtc - *inBerlin == HOUR_US);
        CHECK(*inUtc - *inTokyo == 9 * HOUR_US);
    }
}

TEST_CASE("A broken token is an error wherever it stands", "[query_parser]")
{
    // One query for each form of the grammar.
    const std::vector<std::string> queries = {
        "a:x",
        "\"my col\"=\"x\"",
        "a~/x/",
        "a%\"x\"",
        "s=true",
        "n=1",
        "n>1",
        "n>=1",
        "n<1",
        "n<=1",
        "l in [x, y]",
        "l not in [x]",
        "n in [1..2]",
        "n in [..2]",
        "n in [1..]",
        "t in [2024-01-01..2024-01-02]",
        "(a:x OR b:y) AND NOT c:z",
        "a:x && b:y || !c:z",
        "a:x b:y",
    };
    for (const std::string &query : queries)
    {
        CAPTURE(query);
        REQUIRE(ParseQuery(query).has_value());
        for (const std::size_t offset : TokenOffsets(query))
        {
            // An unterminated string is an error wherever a token may start.
            const std::string broken = query.substr(0, offset) + "\"";
            CAPTURE(broken);
            const auto parsed = ParseQuery(broken);
            REQUIRE_FALSE(parsed.has_value());
            CHECK(parsed.error().offset >= offset);
        }
    }
}

TEST_CASE("A number too large for a double is an error at the number", "[query_parser]")
{
    const auto parsed = ParseQuery("latency = 1e999");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().offset == 10);
    CHECK(parsed.error().message == "invalid numeric literal");
}
