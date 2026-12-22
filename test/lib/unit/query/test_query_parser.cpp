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
/** @brief Parses a query with UTC as the zone for timestamps without an offset. Zone tests pass their own. */
std::expected<FilterExpression, ValidationError> ParseQuery(std::string_view input)
{
    return loglib::ParseQuery(input, TimeZoneContext{});
}
} // namespace

namespace
{

/// Convenience: extract the Leaf out of a parsed expression, or
/// `nullptr` when the top-level node isn't a Leaf. Keeps the test
/// body focused on assertions rather than variant plumbing.
const FilterCondition *AsLeaf(const FilterExpression &expr)
{
    const auto *leaf = std::get_if<FilterExpression::Leaf>(&expr.node);
    return (leaf != nullptr) ? &leaf->condition : nullptr;
}

/// The test of a leaf, which must be of the given kind.
template <class Test> const Test &As(const FilterCondition *leaf)
{
    const auto *test = std::get_if<Test>(&leaf->test);
    REQUIRE(test != nullptr);
    return *test;
}

/// Convenience: parse or `FAIL_CHECK` and return a default value.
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

TEST_CASE("ParseQuery: empty input is match-all", "[query_parser]")
{
    const auto parsed = ParseQuery("");
    REQUIRE(parsed.has_value());
    CHECK(AcceptsEverything(*parsed));
    const auto whitespaceOnly = ParseQuery("   \t\n");
    REQUIRE(whitespaceOnly.has_value());
    CHECK(AcceptsEverything(*whitespaceOnly));
}

TEST_CASE("ParseQuery: string Contains leaf", "[query_parser]")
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

TEST_CASE("ParseQuery: string Exactly is always quoted-only", "[query_parser]")
{
    const auto expr = ParseOrFail("service=\"auth\"");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(std::holds_alternative<TextCondition>(leaf->test));
    CHECK(As<TextCondition>(leaf).match == TextMatch::Exactly);
    CHECK(As<TextCondition>(leaf).pattern == "auth");
}

TEST_CASE("ParseQuery: string Regex uses /.../ delimiters", "[query_parser]")
{
    const auto expr = ParseOrFail("msg ~ /err(or)?/");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(std::holds_alternative<TextCondition>(leaf->test));
    CHECK(As<TextCondition>(leaf).match == TextMatch::RegularExpression);
    CHECK(As<TextCondition>(leaf).pattern == "err(or)?");
}

TEST_CASE("ParseQuery: string Wildcard uses % operator", "[query_parser]")
{
    const auto expr = ParseOrFail("path%\"*.log\"");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(As<TextCondition>(leaf).match == TextMatch::Wildcard);
    CHECK(As<TextCondition>(leaf).pattern == "*.log");
}

TEST_CASE("ParseQuery: numeric equality", "[query_parser]")
{
    const auto expr = ParseOrFail("latency=42");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<NumberCondition>(leaf).min.has_value());
    REQUIRE(As<NumberCondition>(leaf).max.has_value());
    CHECK(*As<NumberCondition>(leaf).min == 42.0);
    CHECK(*As<NumberCondition>(leaf).max == 42.0);
}

TEST_CASE("ParseQuery: numeric one-sided comparisons", "[query_parser]")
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

TEST_CASE("ParseQuery: boolean equality", "[query_parser]")
{
    const auto expr = ParseOrFail("succeeded=true");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(As<BooleanCondition>(leaf) == BooleanCondition{.includeTrue = true, .includeFalse = false});
}

TEST_CASE("ParseQuery: enum list", "[query_parser]")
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

TEST_CASE("ParseQuery: numeric range between a minimum and a maximum", "[query_parser]")
{
    const auto expr = ParseOrFail("latency in [10..100]");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<NumberCondition>(leaf).min.has_value());
    REQUIRE(As<NumberCondition>(leaf).max.has_value());
    CHECK(*As<NumberCondition>(leaf).min == 10.0);
    CHECK(*As<NumberCondition>(leaf).max == 100.0);
}

TEST_CASE("ParseQuery: numeric range with open sides", "[query_parser]")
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

TEST_CASE("ParseQuery: time range recognises ISO literals", "[query_parser]")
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

TEST_CASE("ParseQuery: time comparison recognises ISO literal", "[query_parser]")
{
    const auto expr = ParseOrFail("ts >= 2024-01-02T00:00:00Z");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<TimeCondition>(leaf).begin.has_value());
    CHECK(*As<TimeCondition>(leaf).begin > 0);
}

TEST_CASE("ParseQuery: AND / OR / NOT precedence", "[query_parser]")
{
    // `a AND b OR c` should parse as `(a AND b) OR c`.
    const auto expr = ParseOrFail("service:auth AND level:error OR path:api");
    const auto *orNode = std::get_if<FilterExpression::Or>(&expr.node);
    REQUIRE(orNode != nullptr);
    REQUIRE(orNode->children.size() == 2);
    const auto *inner = std::get_if<FilterExpression::And>(&orNode->children.front().node);
    REQUIRE(inner != nullptr);
    CHECK(inner->children.size() == 2);
}

TEST_CASE("ParseQuery: implicit AND", "[query_parser]")
{
    const auto expr = ParseOrFail("service:auth level:error");
    const auto *andNode = std::get_if<FilterExpression::And>(&expr.node);
    REQUIRE(andNode != nullptr);
    REQUIRE(andNode->children.size() == 2);
}

TEST_CASE("ParseQuery: NOT wraps a leaf", "[query_parser]")
{
    const auto expr = ParseOrFail("NOT service:auth");
    const auto *notNode = std::get_if<FilterExpression::Not>(&expr.node);
    REQUIRE(notNode != nullptr);
    REQUIRE(notNode->child != nullptr);
    CHECK(AsLeaf(*notNode->child) != nullptr);
}

TEST_CASE("ParseQuery: parenthesised group flips precedence", "[query_parser]")
{
    // Without parens this would be `(a) AND (b OR c)` -> the group
    // must be an OR node under the AND.
    const auto expr = ParseOrFail("service:auth AND (level:error OR level:warn)");
    const auto *andNode = std::get_if<FilterExpression::And>(&expr.node);
    REQUIRE(andNode != nullptr);
    REQUIRE(andNode->children.size() == 2);
    const auto *orNode = std::get_if<FilterExpression::Or>(&andNode->children[1].node);
    REQUIRE(orNode != nullptr);
    CHECK(orNode->children.size() == 2);
}

TEST_CASE("ParseQuery: symbolic operators &&, ||, !", "[query_parser]")
{
    const auto expr = ParseOrFail("service:auth && !(level:info) || path:api");
    const auto *orNode = std::get_if<FilterExpression::Or>(&expr.node);
    REQUIRE(orNode != nullptr);
    REQUIRE(orNode->children.size() == 2);
}

TEST_CASE("ParseQuery: quoted column preserves whitespace", "[query_parser]")
{
    const auto expr = ParseOrFail(R"("span id":"abc def")");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(leaf->columnKeys.size() == 1);
    CHECK(leaf->columnKeys.front() == "span id");
    CHECK(As<TextCondition>(leaf).pattern == "abc def");
}

TEST_CASE("ParseQuery: errors carry a caret position", "[query_parser]")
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
        // `service:auth junk` is a valid implicit-AND if `junk`
        // becomes a leaf on its own -- but `junk` has no operator,
        // so the parser errors on that.
        REQUIRE_FALSE(parsed.has_value());
    }
}

TEST_CASE("FormatExpression: round-trips simple leaves", "[query_parser][pretty]")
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
        // The AST must equal the original AST, not the string --
        // the pretty printer is free to normalise whitespace and
        // choose canonical spellings.
        CHECK(*parsed == *reparsed);
    }
}

TEST_CASE("FormatExpression: round-trips composite trees", "[query_parser][pretty]")
{
    const std::string query = "service:auth AND (level in [Warn, Error] OR NOT path:health)";
    const auto parsed = ParseQuery(query);
    REQUIRE(parsed.has_value());
    const std::string formatted = FormatExpression(*parsed);
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(*parsed == *reparsed);
}

TEST_CASE("FormatExpression: round-trips exclusive bounds next to zero", "[query_parser][pretty]")
{
    // An exclusive bound is written as the next double, which for zero is the smallest subnormal number.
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

TEST_CASE("FormatExpression: keeps a group inside a group of the same kind", "[query_parser][pretty]")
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

TEST_CASE("FormatExpression: numeric range renders as an IN range", "[query_parser][pretty]")
{
    const auto parsed = ParseOrFail("latency in [10..100]");
    const std::string out = FormatExpression(parsed);
    // `FormatExpression` canonicalises the keyword to uppercase; the
    // lowercase input still parses (grammar is case-insensitive) but
    // the round-trip output must carry the canonical form.
    CHECK(out.contains("IN ["));
    CHECK(out.contains(".."));
}

// Regression: `col in [true, false]` is the wire form the pretty
// printer emits for `BooleanCondition` (multi-value bool).
// Before the fix `FinishListLeaf` unconditionally stamped the leaf
// as `Enumeration`, so the compiled predicate walked the string-set
// fallback against a `Boolean` column and matched zero rows.
TEST_CASE("ParseQuery: bool-only in-list becomes BooleanCondition", "[query_parser]")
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
        // `[true, "yes"]` isn't a canonical Boolean spelling — keep it
        // on the Enumeration path so hand-typed heterogeneous lists
        // aren't silently misclassified.
        const auto expr = ParseOrFail("field in [true, \"yes\"]");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(std::holds_alternative<EnumerationCondition>(leaf->test));
    }
}

// Regression: a Boolean multi-value leaf must round-trip through
// `FormatExpression` -> `ParseQuery` back to the same AST. The wire
// form is `col in [true, false]`; before the parser fix it came
// back as `Enumeration`, so the ASTs no longer compared equal and
// the compiled predicate matched zero rows.
TEST_CASE("FormatExpression: boolean multi-value round-trips through the parser", "[query_parser][pretty]")
{
    FilterExpression source;
    const FilterCondition rule{.columnKeys = {"succeeded"}, .test = BooleanCondition{}};
    source.node = FilterExpression::Leaf{rule};

    const std::string formatted = FormatExpression(source);
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(source == *reparsed);
}

// Regression: `FormatTimestampMicros` used C++ truncation on the
// second/fraction split, so a negative sub-second value (e.g.
// `-500'000` = 500ms before epoch) rendered on the wrong side of
// the epoch. The correct pretty-print borrows one whole second and
// reflects the fraction, so `-500'000` -> `1969-12-31T23:59:59...`.
TEST_CASE(
    "FormatExpression: sub-second negative timestamp borrows a whole second", "[query_parser][pretty][regression]"
)
{
    // Build a Time leaf directly against a known negative
    // begin-bound so we can eyeball the pretty-print output. The
    // parser round-trips ISO strings back to microseconds, so the
    // AST equality below is the load-bearing invariant.
    FilterExpression source;
    const FilterCondition rule{.columnKeys = {"ts"}, .test = TimeCondition{.begin = -500'000, .end = {}}};
    source.node = FilterExpression::Leaf{rule};

    const std::string formatted = FormatExpression(source);
    // Expect the borrowed second (23:59:59.500000Z) in the output;
    // the previous buggy path emitted the epoch itself.
    CHECK(formatted.contains("1969-12-31T23:59:59.500000Z"));
    CHECK_FALSE(formatted.contains("1970-01-01T00:00:00.500000Z"));

    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(source == *reparsed);
}

// Regression: the top-level match-all tree (`And{}`) must render
// as the empty string so it round-trips through `ParseQuery`.
// Before the fix, `FormatExpression(FilterExpression{})` emitted
// `*` -- which is not in the grammar and reparses to a
// `unexpected character '*'` error, silently breaking the
// header's advertised round-trip guarantee.
TEST_CASE("FormatExpression: match-all round-trips as empty string", "[query_parser][pretty][regression]")
{
    const FilterExpression matchAll{};
    REQUIRE(AcceptsEverything(matchAll));

    const std::string formatted = FormatExpression(matchAll);
    CHECK(formatted.empty());

    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(AcceptsEverything(*reparsed));
}

// Regression: `LexNumber` used to accept a dangling exponent like
// `1e` or `1e+` as a valid Number token, deferring the diagnostic
// to `std::from_chars` at leaf-payload parsing time. The message
// then pointed at the whole token instead of the offending 'e',
// hiding the true cause. The lexer now rejects the token up front
// so the caret lands on the `e`.
TEST_CASE("ParseQuery: numeric literal with dangling exponent errors at the 'e'", "[query_parser][regression]")
{
    SECTION("bare `1e`")
    {
        const auto parsed = ParseQuery("latency=1e");
        REQUIRE_FALSE(parsed.has_value());
        // "latency=1e" -- the `e` sits at offset 9 (0-based).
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

// Regression: `FormatTimestampMicros` used to delegate to
// `gmtime_s` / `gmtime_r`. MSVC's `gmtime_s` returns `EINVAL` for
// every `time_t` below `-43200`, so *any* bound more than twelve
// hours before the epoch hit the `epoch_micros:<n>` fallback -- and
// that marker is not part of the grammar, so the round-trip through
// the Advanced editor turned into a parse error. The formatter now
// does the civil-date arithmetic itself, exactly inverting
// `ParseIsoTimestamp`.
TEST_CASE("FormatExpression: pre-epoch timestamps round-trip", "[query_parser][pretty][regression]")
{
    struct Case
    {
        std::int64_t micros;
        std::string_view expectedIso;
    };
    // `-43'200'000'001` is one microsecond past the point where
    // `gmtime_s` starts failing; the rest walk further back through a
    // leap day and a century boundary (1900 is *not* a leap year, so
    // a formatter that got the rule wrong lands on the wrong day).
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

        // The load-bearing invariant: the printed form re-parses to
        // the identical tree.
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        CHECK(source == *reparsed);
    }
}

// `ParseIsoTimestamp` fed its fields straight into the civil-days
// formula, which silently rolls over out-of-range values --
// `2024-13-45` became 2025-02-14. A typo in a bound therefore became
// a wrong filter instead of an error the editor could underline.
TEST_CASE("ParseQuery: out-of-range calendar fields are parse errors", "[query_parser][regression]")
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
            // A rejected timestamp falls back to the numeric branch,
            // which also refuses it -- either way the query must not
            // parse into a Time leaf with a rolled-over bound.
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

// The previous `hour > 24 || minute > 59 || second > 60` check let
// `24:59:59` roll over into the next day's `00:59:59` -- a silent
// off-by-one for anyone who typed a full-second time with `hour==24`.
// ISO-8601 only allows `24:00:00` (start of the next day); everything
// else with `hour == 24` should be a parse error the editor can
// underline.
TEST_CASE("ParseQuery: hour==24 is only valid at midnight", "[query_parser][regression]")
{
    SECTION("24:00:00 accepted as end-of-day spelling")
    {
        // `24:00:00Z` on 2024-01-01 is midnight of 2024-01-02.
        const auto expr = ParseOrFail("ts >= 2024-01-01T24:00:00Z");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        REQUIRE(As<TimeCondition>(leaf).begin.has_value());
        // Same instant as `2024-01-02T00:00:00Z`.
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

// Mixed-type range bounds (one ISO timestamp, one plain number) used
// to silently drop the number bound: the "Time or Number" branch in
// `FinishRangeUpper` picked Time whenever either side classified as
// timestamp and copied only the `ts*` fields, so
// `col in [2024-01-01T00:00:00Z..42]` became "on or after 2024-01-01"
// with the upper bound gone. Users had no cue.
TEST_CASE("ParseQuery: mixed-type range bounds are parse errors", "[query_parser][regression]")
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

// `MirrorSessionStateToConfiguration` wraps Advanced-only subtrees
// (bare `Or` / `Not` roots produced by the Advanced editor) in a
// top-level `And` so the "top-level Leaf children are already in
// `mSimpleLeaves`" invariant holds. `FormatExpression` used to
// print that wrapper faithfully, so `a OR b` came back through the
// editor as `(a OR b)` -- the parens were harmless but visibly
// jittered on every accept/reopen cycle. Peeling a single-child
// `And` at the root removes the noise.
TEST_CASE("FormatExpression: peels a single-child And wrapper at the root", "[query_parser][pretty][regression]")
{
    SECTION("And([Or([...])]) renders without redundant parens")
    {
        // Build the tree by hand so the wrapping is unambiguous
        // (the parser doesn't produce this shape directly).
        FilterExpression inner = ParseOrFail("service:auth OR level:error");
        std::vector<FilterExpression> children;
        children.push_back(std::move(inner));
        const FilterExpression wrapped = MakeAnd(std::move(children));

        const std::string formatted = FormatExpression(wrapped);
        CAPTURE(formatted);
        CHECK_FALSE(formatted.starts_with("("));
        CHECK_FALSE(formatted.ends_with(")"));
        CHECK(formatted.contains(" OR "));
    }
    SECTION("Semantic round-trip preserved")
    {
        // The AST equality check is the load-bearing invariant --
        // unwrapping is a display concern, not a semantics change.
        const auto original = ParseOrFail("service:auth OR level:error");
        std::vector<FilterExpression> children;
        children.push_back(original);
        const FilterExpression wrapped = MakeAnd(std::move(children));

        const std::string formatted = FormatExpression(wrapped);
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        // Reparse yields the bare `Or` (matching what we'd get for
        // the naked query `a OR b`), which equals `original`.
        CHECK(*reparsed == original);
    }
    SECTION("Multi-child And still uses `AND` separators")
    {
        const auto expr = ParseOrFail("service:auth AND level:error");
        const std::string formatted = FormatExpression(expr);
        CHECK(formatted.contains(" AND "));
    }
}

// `col in []` and `col in [..]` used to parse into a leaf with no
// payload. `CompileCondition` then reported it absent, so the clause
// silently became match-all, and the app's Filters-menu title
// builder tripped a `Q_ASSERT` on the empty payload in Debug. An
// inverted range is the same class of problem from the other side:
// it can never accept a row, so the view goes blank while the editor
// reports "Parsed OK".
TEST_CASE("ParseQuery: payload-less and inverted value lists are errors", "[query_parser][regression]")
{
    SECTION("empty list")
    {
        const auto parsed = ParseQuery("level in []");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("empty"));
        // Caret lands on the `]`.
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

// Regression: `FormatTimestampMicros` did not check the return of
// `gmtime_s` / `strftime`. Windows `gmtime_s` returns `EINVAL` for
// times outside `[0000, 9999]` and leaves the `std::tm` zeroed,
// which `strftime` then rendered as `0000-00-00T00:00:00` -- a
// silently wrong roundtrip. The guarded path falls back to an
// `epoch_micros:<n>` marker instead.
TEST_CASE(
    "FormatExpression: extreme timestamp does not silently render as the epoch", "[query_parser][pretty][regression]"
)
{
    FilterExpression source;
    // Well past year 9999 -- Windows `gmtime_s` returns EINVAL for
    // this. POSIX `gmtime_r` clamps or fails depending on libc;
    // either way we want the guarded fallback to fire rather than
    // rendering as the epoch or 0000-00-00. `int64_t::max() / 2`
    // in microseconds sits ~146'000 years past the epoch, well
    // outside anything `gmtime` accepts.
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

// Regression: `ParseIsoTimestamp` silently accepted a trailing `:`
// after `+HH` as `+HH:00`. The lexer greedily consumed the colon,
// and the parser's post-colon minutes read fell through without
// requiring the two digits.
TEST_CASE("ParseQuery: timezone with trailing colon is rejected", "[query_parser][regression]")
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

// Regression: `col IN [42]` on a numeric column used to compile
// into an `EnumRowPredicate` with a null dictionary. The fallback
// string-set path then failed to match any numeric slot, blanking
// the view without a cue. The parser now demotes single-item
// numeric / timestamp lists so `col IN [42]` behaves like `col = 42`.
TEST_CASE("ParseQuery: single-value numeric IN list demotes to equality", "[query_parser][regression]")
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
        // Multi-item lists still hit the enum path; that's a
        // separate follow-up. Guard the current behaviour so we
        // don't regress the single-item path by accident.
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

// `column NOT IN [...]` is sugar for `NOT (column IN [...])`. Keeps
// SQL-style queries working without forcing users to wrap.
TEST_CASE("ParseQuery: NOT IN sugar wraps the IN leaf in NOT", "[query_parser]")
{
    const auto expr = ParseOrFail("level not in [Debug, Trace]");
    const auto *notNode = std::get_if<FilterExpression::Not>(&expr.node);
    REQUIRE(notNode != nullptr);
    REQUIRE(notNode->child != nullptr);
    const FilterCondition *inner = AsLeaf(*notNode->child);
    REQUIRE(inner != nullptr);
    CHECK(std::holds_alternative<EnumerationCondition>(inner->test));
    CHECK(As<EnumerationCondition>(inner).values.size() == 2);

    // `NOT` without a following `IN` at leaf position stays an error.
    const auto bad = ParseQuery("level not error");
    CHECK_FALSE(bad.has_value());
}

// ---------------------------------------------------------------------------
// Additional coverage: lexer error paths, alternate token shapes, quoted /
// regex escape sequences, parser error paths, operator+value combos, IN /
// NOT error branches, and pretty-print variants. Aims to exhaust the
// branches the "grammar happy path" suite above doesn't touch, so a
// regression in any error message or classification stays a caught mistake
// instead of a silent behaviour change.
// ---------------------------------------------------------------------------

// -- Lexer error paths -------------------------------------------------------

TEST_CASE("ParseQuery: lexer rejects unexpected characters", "[query_parser][lexer][errors]")
{
    // Every char that is neither an ident start, a digit, nor an
    // operator/bracket/quote must fail with an "unexpected character"
    // error carrying the offset. Covers the fallthrough at the end of
    // `Lexer::Next`.
    for (const std::string_view q : {"@val", "?val", "#val", "*val", "^val", "$val"})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().offset == 0);
        CHECK(parsed.error().message.contains("unexpected"));
    }
}

TEST_CASE("ParseQuery: unterminated quoted string is a lexer error", "[query_parser][lexer][errors]")
{
    // Hits the fallthrough at the end of `LexQuoted` (no closing `"`).
    const auto parsed = ParseQuery("service:\"unterm");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("unterminated"));
}

TEST_CASE("ParseQuery: unterminated regex literal is a lexer error", "[query_parser][lexer][errors]")
{
    // Hits `NextRegex`'s "unterminated regex literal" fallthrough.
    const auto parsed = ParseQuery("msg ~ /unterm");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("unterminated"));
}

TEST_CASE("ParseQuery: `~` without a `/` regex literal is a lexer error", "[query_parser][lexer][errors]")
{
    // `NextRegex` starts by requiring `/`; anything else including EOI
    // hits the "expected '/' to open regex literal" branch.
    SECTION("bare `~` at EOI")
    {
        const auto parsed = ParseQuery("msg ~");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("regex literal"));
    }
    SECTION("`~` followed by a non-`/` token")
    {
        const auto parsed = ParseQuery("msg ~ err");
        REQUIRE_FALSE(parsed.has_value());
    }
}

// -- Lexer alternative token shapes -----------------------------------------

TEST_CASE("ParseQuery: numeric one-sided `<` and `>` bounds", "[query_parser]")
{
    // Pins the strict vs inclusive contract on all four comparison
    // ops; a semantic swap between `<` and `<=` would fail here.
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

TEST_CASE("ParseQuery: time one-sided `<`, `<=`, `>`, `>=` bounds", "[query_parser]")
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

TEST_CASE("ParseQuery: signed numeric literals in comparisons", "[query_parser]")
{
    // `LexNumber` accepts a leading `+`/`-` when followed by a digit,
    // so `col > -1.5` tokens as a single Number `- 1.5`.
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

// -- Quoted string escape sequences -----------------------------------------

TEST_CASE("ParseQuery: quoted string escape sequences", "[query_parser][lexer]")
{
    // One SECTION per arm of the `LexQuoted` switch (`"`, `\\`, `n`,
    // `r`, `t`, default) so a swap between arms fails visibly.
    SECTION("\\\" produces a literal quote")
    {
        const auto expr = ParseOrFail(R"(col=" a\"b ")");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == " a\"b ");
    }
    SECTION("\\\\ produces a literal backslash")
    {
        const auto expr = ParseOrFail(R"(col="a\\b")");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "a\\b");
    }
    SECTION("\\n produces a newline")
    {
        const auto expr = ParseOrFail(R"(col="a\nb")");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "a\nb");
    }
    SECTION("\\r produces a carriage return")
    {
        const auto expr = ParseOrFail(R"(col="a\rb")");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "a\rb");
    }
    SECTION("\\t produces a tab")
    {
        const auto expr = ParseOrFail(R"(col="a\tb")");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "a\tb");
    }
    SECTION("unknown escape falls through to the literal char")
    {
        // `\x` isn't a defined escape; the default arm drops the `\\`
        // and keeps the `x` verbatim.
        const auto expr = ParseOrFail(R"(col="a\xb")");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "axb");
    }
}

TEST_CASE("ParseQuery: regex literal escape sequences", "[query_parser][lexer]")
{
    SECTION("\\/ collapses to a literal `/` inside the body")
    {
        // Users need to match a `/` inside a path segment; the lexer
        // must accept `\\/` as an escaped delimiter and hand `/` to
        // the regex engine.
        const auto expr = ParseOrFail("path ~ /etc\\/pass/");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "etc/pass");
    }
    SECTION("other backslash escapes are preserved verbatim")
    {
        // `\d` etc. are decoded by `QRegularExpression`, not by the
        // lexer, so they must arrive with the backslash intact.
        const auto expr = ParseOrFail("msg ~ /\\d+/");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "\\d+");
    }
}

// -- Wildcard operator error paths ------------------------------------------

TEST_CASE("ParseQuery: `%` without a pattern is a parse error", "[query_parser][errors]")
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

TEST_CASE("ParseQuery: `%` accepts a bareword pattern", "[query_parser]")
{
    // `FinishStringLeaf` for `Wildcard` accepts both Quoted and Ident
    // right-hand sides; the Ident arm was under-tested by the initial
    // suite (only Quoted).
    const auto expr = ParseOrFail("path% abc");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(As<TextCondition>(leaf).match == TextMatch::Wildcard);
    CHECK(As<TextCondition>(leaf).pattern == "abc");
}

// -- ISO timestamp shape variations -----------------------------------------

TEST_CASE("ParseQuery: date-only ISO literal is accepted", "[query_parser]")
{
    // `TryLexIsoTimestamp` accepts bare `YYYY-MM-DD` without a `T`
    // portion; the parser then lands at midnight UTC on that day.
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

TEST_CASE("ParseQuery: ISO timestamp accepts space separator between date and time", "[query_parser]")
{
    // `TryLexIsoTimestamp` matches on both `T` and space so the shape
    // `FormatTimestampMicros` doesn't emit (space) is still safe to
    // paste in.
    const auto expr = ParseOrFail("ts >= 2024-01-02 03:04:05Z");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    REQUIRE(As<TimeCondition>(leaf).begin.has_value());
}

TEST_CASE("ParseQuery: ISO timestamp fractional-second separators", "[query_parser]")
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

TEST_CASE("ParseQuery: ISO timestamp timezone shapes", "[query_parser]")
{
    // `+HH`, `+HHMM`, `+HH:MM` all pin to the same instant when the
    // offsets are numerically equal.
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

TEST_CASE("ParseQuery: ISO timestamp rejects malformed time portion", "[query_parser][errors]")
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

TEST_CASE("ParseQuery: numeric literal with malformed prefix is a lexer error", "[query_parser][lexer][errors]")
{
    // Bare `.` (without a leading digit and no `..` continuation) is
    // an unexpected character; the sign-check in `Lexer::Next` needs a
    // following digit to enter `LexNumber`.
    for (const std::string_view q : {"latency=.", "latency=1..", "latency=+"})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        CHECK_FALSE(parsed.has_value());
    }
}

// -- Parser: leaf `=` payload shapes ----------------------------------------

TEST_CASE("ParseQuery: `=` payload alternatives", "[query_parser]")
{
    SECTION("bareword ident -> String Exactly")
    {
        // The Ident arm of `FinishEqLeaf` was under-tested by the
        // initial suite (Quoted-only).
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

TEST_CASE("ParseQuery: `:` payload alternatives", "[query_parser]")
{
    SECTION("number payload becomes a String Contains")
    {
        // `:` treats the RHS as literal text, so `latency:42` matches
        // rows whose `latency` cell contains the substring "42".
        const auto expr = ParseOrFail("latency:42");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(std::holds_alternative<TextCondition>(leaf->test));
        CHECK(As<TextCondition>(leaf).match == TextMatch::Contains);
        CHECK(As<TextCondition>(leaf).pattern == "42");
    }
    SECTION("true payload becomes a String Contains (not Boolean)")
    {
        // Only `=` promotes `true`/`false` to a Boolean leaf; the `:`
        // arm keeps them as literal-text substring matches.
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

TEST_CASE("ParseQuery: leaf without an operator errors", "[query_parser][errors]")
{
    const auto parsed = ParseQuery("service");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("operator"));
}

TEST_CASE("ParseQuery: leaf without a column name errors", "[query_parser][errors]")
{
    // Bare operator without an ident/quoted column can't start a leaf;
    // `ParseLeaf` bails on the first non-Ident/non-Quoted lookahead.
    for (const std::string_view q : {"= value", ": value", "> 42", "in [a]"})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        CHECK_FALSE(parsed.has_value());
    }
}

TEST_CASE("ParseQuery: comparison operator without a value errors", "[query_parser][errors]")
{
    for (const std::string_view q : {"latency >", "latency <", "latency >=", "latency <="})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("comparison operator"));
    }
}

TEST_CASE("ParseQuery: comparison against a non-numeric bareword errors", "[query_parser][errors]")
{
    // `FinishCompareLeaf` accepts an Ident token but then tries
    // `ParseIsoTimestamp` / `ParseDouble`; when neither parses, the
    // caret points at the operator with a helpful message.
    const auto parsed = ParseQuery("latency > abc");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("number or ISO timestamp"));
}

// -- Parser: IN [...] error paths -------------------------------------------

TEST_CASE("ParseQuery: `IN` without an opening bracket errors", "[query_parser][errors]")
{
    const auto parsed = ParseQuery("level in warn");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("'[' to open value list"));
}

TEST_CASE("ParseQuery: IN with a non-value first token errors", "[query_parser][errors]")
{
    // `FinishInLeaf` restricts the first token to
    // Number/Ident/Quoted/True/False/RBracket/DotDot; every other
    // token hits the "expected a value or ']'" branch.
    for (const std::string_view q : {"level in [(a)]", "level in [>a]", "level in [=a]"})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        CHECK_FALSE(parsed.has_value());
    }
}

TEST_CASE("ParseQuery: IN list missing the next value errors", "[query_parser][errors]")
{
    // `FinishListLeaf` requires an Ident/Quoted/Number/True/False
    // after each comma; a trailing comma or non-value token errors.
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

TEST_CASE("ParseQuery: IN list missing closing bracket errors", "[query_parser][errors]")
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

TEST_CASE("ParseQuery: range bound that classifies as neither number nor timestamp errors", "[query_parser][errors]")
{
    // `FinishRangeUpper` runs each bound through `classify` (tries ISO
    // then double); a quoted bareword fails both.
    //
    // Bareword idents can't be used here because `IsIdentChar`
    // includes `.`, so `abc..10` lexes as a single ident token; only
    // quoted strings force the range-separator split while still
    // failing `ParseIsoTimestamp` and `ParseDouble`.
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

TEST_CASE("ParseQuery: open-lower time range parses", "[query_parser]")
{
    // Covers the `[..end]` branch in `FinishInLeaf` that jumps
    // straight into `FinishRangeUpper` without a firstTok.
    const auto expr = ParseOrFail("ts in [..2024-01-02T00:00:00Z]");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK_FALSE(As<TimeCondition>(leaf).begin.has_value());
    REQUIRE(As<TimeCondition>(leaf).end.has_value());
}

TEST_CASE("ParseQuery: multi-value numeric IN list stays Enumeration", "[query_parser]")
{
    // `FinishListLeaf` only demotes single-item numeric/timestamp
    // lists to Number/Time; multi-item lists stay Enumeration so the
    // enum-set predicate handles them (see the pretty-print regression
    // suite for the boolean multi-value round-trip).
    const auto expr = ParseOrFail("latency in [1, 2, 3]");
    const FilterCondition *leaf = AsLeaf(expr);
    REQUIRE(leaf != nullptr);
    CHECK(std::holds_alternative<EnumerationCondition>(leaf->test));
    CHECK(As<EnumerationCondition>(leaf).values.size() == 3);
}

TEST_CASE("ParseQuery: NOT without following IN at leaf position errors", "[query_parser][errors]")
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

// -- Parser: group / trailing / grouping errors -----------------------------

TEST_CASE("ParseQuery: unbalanced grouping errors", "[query_parser][errors]")
{
    SECTION("missing closing paren")
    {
        const auto parsed = ParseQuery("(service:auth");
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().message.contains("')'"));
    }
    SECTION("missing closing paren nested")
    {
        // Two levels deep so `ParseAtom` sees `LParen` twice and only
        // one `RParen`; the inner group closes fine, the outer one
        // errors on End.
        const auto parsed = ParseQuery("((service:auth AND level:error)");
        REQUIRE_FALSE(parsed.has_value());
    }
    SECTION("stray closing paren after a leaf")
    {
        const auto parsed = ParseQuery("service:auth)");
        REQUIRE_FALSE(parsed.has_value());
    }
}

TEST_CASE("ParseQuery: trailing tokens after a complete expression error", "[query_parser][errors]")
{
    // `Parser::Parse` requires `End` after `ParseOr` returns; any
    // residual token surfaces via "unexpected trailing tokens".
    const auto parsed = ParseQuery("service:auth ]");
    REQUIRE_FALSE(parsed.has_value());
}

// -- Pretty-print variants --------------------------------------------------

TEST_CASE("FormatExpression: string match kinds round-trip", "[query_parser][pretty]")
{
    // One SECTION per `TextMatch` arm of `AppendLeaf` so a
    // dispatch swap fails visibly.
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
        // Body contains a `/` so the emitter must escape it as `\\/`;
        // the round-trip through `NextRegex`'s escape decoder puts
        // the `/` back on the way in.
        const auto parsed = ParseOrFail("path ~ /etc\\/pass/");
        const std::string formatted = FormatExpression(parsed);
        CHECK(formatted.contains("\\/"));
        const auto reparsed = ParseQuery(formatted);
        REQUIRE(reparsed.has_value());
        CHECK(*reparsed == parsed);
    }
}

TEST_CASE("FormatExpression: numeric leaf shapes", "[query_parser][pretty]")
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
        // Directly build a numeric leaf with neither bound set to
        // exercise the fallthrough branch in `AppendLeaf`'s Number
        // case (a shape the parser itself won't produce, but which the
        // formatter still needs to handle for hand-edited configs).
        FilterExpression expr;
        const FilterCondition rule{.columnKeys = {"latency"}, .test = NumberCondition{}};
        expr.node = FilterExpression::Leaf{rule};
        const std::string formatted = FormatExpression(expr);
        CHECK(formatted.contains(" IN []"));
    }
}

TEST_CASE("FormatExpression: time leaf shapes", "[query_parser][pretty]")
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

TEST_CASE("FormatExpression: boolean leaf shapes", "[query_parser][pretty]")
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
        // `AppendLeaf` collapses to `IN []` when neither `true` nor
        // `false` is selected; a shape the parser rejects (empty list)
        // but that shows up in hand-edited or partially-materialised
        // configs.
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

TEST_CASE("FormatExpression: enumeration leaf renders as an IN list", "[query_parser][pretty]")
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

TEST_CASE("FormatExpression: `Or` inside `And` is parenthesised", "[query_parser][pretty]")
{
    // `AppendOr` adds parens whenever `parent > Precedence::Or`, which
    // fires when an `Or` node is a child of an `And`. Parse a query
    // that produces exactly that shape and check the output preserves
    // the grouping.
    const auto parsed = ParseOrFail("service:auth AND (level:error OR level:warn)");
    const std::string formatted = FormatExpression(parsed);
    CAPTURE(formatted);
    // The parenthesised `Or` group must survive round-trip; naked
    // spelling would flip precedence.
    CHECK(formatted.contains("("));
    CHECK(formatted.contains(")"));
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(*reparsed == parsed);
}

TEST_CASE("FormatExpression: `And` under `Not` is parenthesised", "[query_parser][pretty]")
{
    // `AppendAnd` adds parens whenever `parent > Precedence::And`.
    // `Or` is below `And` so `Or`-parent doesn't need parens (natural
    // precedence carries the grouping); `Not` sits *above* `And`, so
    // an `And` under a `Not` must be parenthesised or the negation
    // would swallow only the first conjunct.
    const auto parsed = ParseOrFail("NOT (service:auth AND level:error)");
    const std::string formatted = FormatExpression(parsed);
    CAPTURE(formatted);
    CHECK(formatted.contains("("));
    CHECK(formatted.contains(")"));
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(*reparsed == parsed);
}

TEST_CASE("FormatExpression: nested empty `Or` renders as `()`", "[query_parser][pretty]")
{
    // Empty `Or` isn't in the grammar as a source, but
    // `MirrorSessionStateToConfiguration` can produce transient shapes
    // where it appears nested inside an `And`. The debug placeholder
    // `()` is what `AppendOr` emits for the empty-children branch.
    FilterExpression expr;
    std::vector<FilterExpression> children;
    children.emplace_back(); // default = empty And, will render as "*"
    // Replace first with an empty Or so `AppendOr` fires the empty
    // branch; wrap in an outer And so the Or isn't the root
    // (root empty-Or would take the `AcceptsEverything` early exit? No --
    // `AcceptsEverything` only matches empty `And`).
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

TEST_CASE("FormatExpression: `Not` with null child renders as `NOT ()`", "[query_parser][pretty]")
{
    // `Not` default-constructs with `child == nullptr`; the parser
    // never produces this shape (the `MakeNot` factory always seeds
    // `child`), but hand-edited configs can.
    FilterExpression expr;
    expr.node = FilterExpression::Not{};
    const std::string formatted = FormatExpression(expr);
    CAPTURE(formatted);
    CHECK(formatted.contains("NOT"));
    CHECK(formatted.contains("()"));
}

// -- FilterExpression::Not copy assignment and null-child equality ----------

TEST_CASE("FilterExpression::Not deep-copies the child on assignment", "[query_parser][filter_expression]")
{
    // `Not::operator=` copies the wrapped `FilterExpression` so two
    // sibling `Not` values stay independent -- a shared pointer would
    // let a mutation on one affect the other.
    FilterExpression sourceInner = ParseOrFail("service:auth");
    FilterExpression::Not lhs{std::move(sourceInner)};
    FilterExpression::Not rhs;
    rhs = lhs;
    REQUIRE(rhs.child != nullptr);
    REQUIRE(lhs.child != nullptr);
    // Distinct addresses -> genuine deep copy.
    CHECK(rhs.child.get() != lhs.child.get());
    // But the wrapped values compare equal.
    CHECK(*rhs.child == *lhs.child);
}

TEST_CASE("FilterExpression::Not self-assignment is a no-op", "[query_parser][filter_expression]")
{
    // The `if (this != &other)` self-check in `Not::operator=` guards
    // against reset-then-copy corruption on `x = x`.
    FilterExpression::Not value{ParseOrFail("svc:auth")};
    const FilterExpression *originalChild = value.child.get();
    // NOLINTNEXTLINE(clang-diagnostic-self-assign-overloaded): intentional
    value = value;
    REQUIRE(value.child != nullptr);
    // Same address -> the guard preserved the storage.
    CHECK(value.child.get() == originalChild);
}

TEST_CASE("FilterExpression::Not equality handles null children", "[query_parser][filter_expression]")
{
    // `operator==` on `Not` explicitly checks both-null / one-null
    // before dereferencing so hand-edited configs don't UB-crash.
    SECTION("both null compare equal")
    {
        FilterExpression::Not lhs;
        FilterExpression::Not rhs;
        CHECK(lhs == rhs);
    }
    SECTION("one null vs one populated compare unequal")
    {
        FilterExpression::Not lhs;
        FilterExpression::Not rhs{ParseOrFail("svc:auth")};
        CHECK_FALSE(lhs == rhs);
        CHECK_FALSE(rhs == lhs);
    }
    SECTION("two populated compare equal iff the wrapped trees match")
    {
        FilterExpression::Not lhs{ParseOrFail("svc:auth")};
        FilterExpression::Not rhs{ParseOrFail("svc:auth")};
        CHECK(lhs == rhs);
        FilterExpression::Not other{ParseOrFail("svc:other")};
        CHECK_FALSE(lhs == other);
    }
}

TEST_CASE(
    "ParseQuery rejects excessive nesting instead of overflowing the stack", "[query_parser][nesting][regression]"
)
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

TEST_CASE("ParseQuery reads time bounds without a zone in the zone it is given", "[query_parser][naive]")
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
