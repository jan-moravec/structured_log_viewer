#include <loglib/config/filter_expression.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <catch2/catch_all.hpp>

#include <expected>
#include <string>
#include <string_view>
#include <variant>

using namespace loglib;

namespace
{

/** @brief Parses a query with UTC as the zone for timestamps without an offset. Zone tests pass their own. */
std::expected<FilterExpression, ValidationError> ParseQuery(std::string_view input)
{
    return loglib::ParseQuery(input, TimeZoneContext{});
}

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

// ---------------------------------------------------------------------------
// Additional coverage: lexer error paths, alternate token shapes, quoted /
// regex escape sequences, parser error paths, operator+value combos, IN /
// NOT error branches, and pretty-print variants. Aims to exhaust the
// branches the "grammar happy path" suite above doesn't touch, so a
// regression in any error message or classification stays a caught mistake
// instead of a silent behaviour change.
// ---------------------------------------------------------------------------

// -- Lexer error paths -------------------------------------------------------

TEST_CASE("ParseQuery: lexer rejects unexpected characters", "[query_lexer][lexer][errors]")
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

TEST_CASE("ParseQuery: unterminated quoted string is a lexer error", "[query_lexer][lexer][errors]")
{
    // Hits the fallthrough at the end of `LexQuoted` (no closing `"`).
    const auto parsed = ParseQuery("service:\"unterm");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("unterminated"));
}

TEST_CASE("ParseQuery: unterminated regex literal is a lexer error", "[query_lexer][lexer][errors]")
{
    // Hits `NextRegex`'s "unterminated regex literal" fallthrough.
    const auto parsed = ParseQuery("msg ~ /unterm");
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().message.contains("unterminated"));
}

TEST_CASE("ParseQuery: `~` without a `/` regex literal is a lexer error", "[query_lexer][lexer][errors]")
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

// -- Quoted string escape sequences -----------------------------------------

TEST_CASE("ParseQuery: quoted string escape sequences", "[query_lexer][lexer]")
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

TEST_CASE("ParseQuery: regex literal escape sequences", "[query_lexer][lexer]")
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

TEST_CASE("ParseQuery: numeric literal with malformed prefix is a lexer error", "[query_lexer][lexer][errors]")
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
