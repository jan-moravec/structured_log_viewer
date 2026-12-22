#include <loglib/config/filter_expression.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <catch2/catch_all.hpp>

#include <string_view>
#include <utility>

using namespace loglib;

namespace
{

/// Convenience: parse or `FAIL_CHECK` and return a default value.
FilterExpression ParseOrFail(std::string_view input)
{
    auto parsed = ParseQuery(input, TimeZoneContext{});
    if (!parsed.has_value())
    {
        FAIL_CHECK("parse failed at offset " << parsed.error().offset.value_or(0) << ": " << parsed.error().message);
        return {};
    }
    return std::move(*parsed);
}

} // namespace

// -- FilterExpression::Not copy assignment and null-child equality ----------

TEST_CASE("FilterExpression::Not deep-copies the child on assignment", "[filter_expression]")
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

TEST_CASE("FilterExpression::Not self-assignment is a no-op", "[filter_expression]")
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

TEST_CASE("FilterExpression::Not equality handles null children", "[filter_expression]")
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
