#include <loglib/config/filter_expression.hpp>
#include <loglib/query/query_format.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <catch2/catch_all.hpp>

#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace loglib;

namespace
{

/** @brief Parses a query with UTC as the zone for timestamps without an offset. Zone tests pass their own. */
std::expected<FilterExpression, ValidationError> ParseQuery(std::string_view input)
{
    return loglib::ParseQuery(input, TimeZoneContext{});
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

TEST_CASE("FormatExpression: round-trips simple leaves", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: round-trips composite trees", "[query_format][pretty]")
{
    const std::string query = "service:auth AND (level in [Warn, Error] OR NOT path:health)";
    const auto parsed = ParseQuery(query);
    REQUIRE(parsed.has_value());
    const std::string formatted = FormatExpression(*parsed);
    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(*parsed == *reparsed);
}

TEST_CASE("FormatExpression: round-trips exclusive bounds next to zero", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: keeps a group inside a group of the same kind", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: numeric range renders as an IN range", "[query_format][pretty]")
{
    const auto parsed = ParseOrFail("latency in [10..100]");
    const std::string out = FormatExpression(parsed);
    // `FormatExpression` canonicalises the keyword to uppercase; the
    // lowercase input still parses (grammar is case-insensitive) but
    // the round-trip output must carry the canonical form.
    CHECK(out.contains("IN ["));
    CHECK(out.contains(".."));
}

// Regression: a Boolean multi-value leaf must round-trip through
// `FormatExpression` -> `ParseQuery` back to the same AST. The wire
// form is `col in [true, false]`; before the parser fix it came
// back as `Enumeration`, so the ASTs no longer compared equal and
// the compiled predicate matched zero rows.
TEST_CASE("FormatExpression: boolean multi-value round-trips through the parser", "[query_format][pretty]")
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
    "FormatExpression: sub-second negative timestamp borrows a whole second", "[query_format][pretty][regression]"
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
TEST_CASE("FormatExpression: match-all round-trips as empty string", "[query_format][pretty][regression]")
{
    const FilterExpression matchAll{};
    REQUIRE(AcceptsEverything(matchAll));

    const std::string formatted = FormatExpression(matchAll);
    CHECK(formatted.empty());

    const auto reparsed = ParseQuery(formatted);
    REQUIRE(reparsed.has_value());
    CHECK(AcceptsEverything(*reparsed));
}

// Regression: `FormatTimestampMicros` used to delegate to
// `gmtime_s` / `gmtime_r`. MSVC's `gmtime_s` returns `EINVAL` for
// every `time_t` below `-43200`, so *any* bound more than twelve
// hours before the epoch hit the `epoch_micros:<n>` fallback -- and
// that marker is not part of the grammar, so the round-trip through
// the Advanced editor turned into a parse error. The formatter now
// does the civil-date arithmetic itself, exactly inverting
// `ParseIsoTimestamp`.
TEST_CASE("FormatExpression: pre-epoch timestamps round-trip", "[query_format][pretty][regression]")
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

// `MirrorSessionStateToConfiguration` wraps Advanced-only subtrees
// (bare `Or` / `Not` roots produced by the Advanced editor) in a
// top-level `And` so the "top-level Leaf children are already in
// `mSimpleLeaves`" invariant holds. `FormatExpression` used to
// print that wrapper faithfully, so `a OR b` came back through the
// editor as `(a OR b)` -- the parens were harmless but visibly
// jittered on every accept/reopen cycle. Peeling a single-child
// `And` at the root removes the noise.
TEST_CASE("FormatExpression: peels a single-child And wrapper at the root", "[query_format][pretty][regression]")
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

// Regression: `FormatTimestampMicros` did not check the return of
// `gmtime_s` / `strftime`. Windows `gmtime_s` returns `EINVAL` for
// times outside `[0000, 9999]` and leaves the `std::tm` zeroed,
// which `strftime` then rendered as `0000-00-00T00:00:00` -- a
// silently wrong roundtrip. The guarded path falls back to an
// `epoch_micros:<n>` marker instead.
TEST_CASE(
    "FormatExpression: extreme timestamp does not silently render as the epoch", "[query_format][pretty][regression]"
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

// -- Pretty-print variants --------------------------------------------------

TEST_CASE("FormatExpression: string match kinds round-trip", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: numeric leaf shapes", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: time leaf shapes", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: boolean leaf shapes", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: enumeration leaf renders as an IN list", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: `Or` inside `And` is parenthesised", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: `And` under `Not` is parenthesised", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: nested empty `Or` renders as `()`", "[query_format][pretty]")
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

TEST_CASE("FormatExpression: `Not` with null child renders as `NOT ()`", "[query_format][pretty]")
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
