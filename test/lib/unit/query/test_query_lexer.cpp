#include <loglib/config/filter_expression.hpp>
#include <loglib/query/internal/query_lexer.hpp>
#include <loglib/query/query_format.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <expected>
#include <initializer_list>
#include <string>
#include <string_view>
#include <variant>

using namespace loglib;

namespace
{

/** Parses a query with UTC as the zone for timestamps without an offset. */
std::expected<FilterExpression, ValidationError> ParseQuery(std::string_view input)
{
    return ParseQuery(input, TimeZoneContext{});
}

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

TEST_CASE("An unexpected character is an error at its offset", "[query_lexer]")
{
    // Characters that start no token.
    for (const std::string_view q : {"@val", "?val", "#val", "*val", "^val", "$val"})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().offset == 0);
        CHECK(parsed.error().message.contains("unexpected"));
    }
}

TEST_CASE("A word outside ASCII needs no quotes", "[query_lexer]")
{
    const std::string word = "\xC5\xBElu\xC5\xA5";
    const std::string query = word + ":" + word;
    const FilterExpression expression = ParseOrFail(query);
    const FilterCondition *leaf = AsLeaf(expression);
    REQUIRE(leaf != nullptr);
    REQUIRE(leaf->columnKeys.size() == 1);
    CHECK(leaf->columnKeys.front() == word);
    CHECK(FormatExpression(expression) == query);
}

TEST_CASE("An unterminated quoted string is an error", "[query_lexer]")
{
    // The quote is never closed.
    const auto parsed = ParseQuery("service:\"unterm");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("unterminated"));
}

TEST_CASE("An unterminated regex literal is an error", "[query_lexer]")
{
    // The slash is never closed.
    const auto parsed = ParseQuery("msg ~ /unterm");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("unterminated"));
}

TEST_CASE("A tilde without a regex literal is an error", "[query_lexer]")
{
    // A regex literal starts with a slash, and the end of the input is no slash.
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

TEST_CASE("A quoted string decodes its escape sequences", "[query_lexer]")
{
    // One section for each escape, so that two swapped escapes show up.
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
        // An unknown escape drops the backslash and keeps the character.
        const auto expr = ParseOrFail(R"(col="a\xb")");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "axb");
    }
}

TEST_CASE("A regex literal keeps its escapes apart from the delimiter", "[query_lexer]")
{
    SECTION("\\/ collapses to a literal `/` inside the body")
    {
        // An escaped slash does not end the literal and reaches the regex as a plain slash.
        const auto expr = ParseOrFail("path ~ /etc\\/pass/");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "etc/pass");
    }
    SECTION("other backslash escapes are preserved verbatim")
    {
        // Other escapes belong to the regex, so the backslash stays.
        const auto expr = ParseOrFail("msg ~ /\\d+/");
        const FilterCondition *leaf = AsLeaf(expr);
        REQUIRE(leaf != nullptr);
        CHECK(As<TextCondition>(leaf).pattern == "\\d+");
    }
}

TEST_CASE("A number with a malformed start is an error", "[query_lexer]")
{
    // A dot or a sign that no digit follows starts no number.
    for (const std::string_view q : {"latency=.", "latency=1..", "latency=+"})
    {
        CAPTURE(q);
        const auto parsed = ParseQuery(q);
        CHECK_FALSE(parsed.has_value());
    }
}

TEST_CASE("ParseDouble reads only what the query grammar calls a number", "[query_lexer]")
{
    using loglib::internal::query::ParseDouble;

    CHECK(ParseDouble("1.5") == 1.5);
    CHECK(ParseDouble("-2e3") == -2000.0);
    CHECK(ParseDouble("4.9e-324").has_value());

    const std::string withZeroByte("1\0", 2);
    for (const std::string_view text : std::initializer_list<std::string_view>{
             "",
             " 1",
             "0x10",
             "0X1",
             "-0x10",
             "+0X1",
             withZeroByte,
             "inf",
             "nan",
             "1e999",
             "1.5x",
             "x",
         })
    {
        CAPTURE(text);
        CHECK_FALSE(ParseDouble(text).has_value());
    }
}

TEST_CASE("ParseIsoTimestamp checks every field of a timestamp", "[query_lexer]")
{
    using loglib::internal::query::ParseIsoTimestamp;
    const TimeZoneContext utc;
    constexpr std::int64_t SECOND = 1'000'000;
    // 2024-01-02T00:00:00Z.
    constexpr std::int64_t DAY = 1'704'153'600 * SECOND;
    constexpr std::int64_t AT_03_04 = DAY + (((3 * 3600) + (4 * 60)) * SECOND);

    CHECK(ParseIsoTimestamp("2024-01-02", utc) == DAY);
    CHECK(ParseIsoTimestamp("2024-01-02T03:04", utc) == AT_03_04);
    CHECK(ParseIsoTimestamp("2024-01-02 03:04:05Z", utc) == AT_03_04 + (5 * SECOND));
    CHECK(ParseIsoTimestamp("2024-01-02T03:04:00.25Z", utc) == AT_03_04 + (SECOND / 4));
    CHECK(ParseIsoTimestamp("2024-01-02T03:04+01:30", utc) == AT_03_04 - (5400 * SECOND));
    CHECK(ParseIsoTimestamp("2024-01-02T03:04-0130", utc) == AT_03_04 + (5400 * SECOND));
    CHECK(ParseIsoTimestamp("2024-01-02T03:04+01", utc) == AT_03_04 - (3600 * SECOND));
    CHECK(ParseIsoTimestamp("2024-01-02T24:00:00", utc) == DAY + (86'400 * SECOND));

    for (const std::string_view text : {
             // Year, month and day.
             "24-01-02",
             "2024",
             "2024/01/02",
             "2024-x1-02",
             "2024-13-02",
             "2024-01/02",
             "2024-01-x2",
             "2024-02-30",
             // Hour, minute and second.
             "2024-01-02T3:04",
             "2024-01-02T03-04",
             "2024-01-02T03:x4",
             "2024-01-02T03:04:5",
             "2024-01-02T25:00",
             "2024-01-02T00:60",
             "2024-01-02T00:00:61",
             "2024-01-02T24:00:01",
             "2024-01-02T24:00:00.5",
             // Zone.
             "2024-01-02T03:04+2",
             "2024-01-02T03:04+24:00",
             "2024-01-02T03:04+01:60",
             "2024-01-02T03:04+01:",
             "2024-01-02T03:04+013",
             // Text after the end.
             "2024-01-02T03:04Zx",
             "2024-01-02x",
         })
    {
        CAPTURE(text);
        CHECK_FALSE(ParseIsoTimestamp(text, utc).has_value());
    }
}
