#include <loglib/config/filter_expression.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>
#include <initializer_list>

#include <catch2/catch_all.hpp>

#include <string_view>
#include <utility>

using namespace loglib;

namespace
{

/** The parsed query. A query that does not parse fails the case and gives the default expression. */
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

/** Applies each change to a copy of the value and expects the copy to differ from it. */
template <typename T> void CheckEveryChangeCounts(const T &base, std::initializer_list<void (*)(T &)> changes)
{
    CHECK(base == T{base});
    std::size_t index = 0;
    for (const auto change : changes)
    {
        CAPTURE(index++);
        T changed = base;
        change(changed);
        CHECK_FALSE(changed == base);
    }
}

} // namespace

TEST_CASE("FilterExpression::Not deep-copies the child on assignment", "[filter_expression]")
{
    // Each copy of a NOT owns its own child, so a change to one does not show in the other.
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
    // Assigning a value to itself must not destroy the child before it is copied.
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
    // A NOT without a child can come from a hand-edited configuration.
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

TEST_CASE("Filter conditions differ when any member differs", "[filter_expression]")
{
    CheckEveryChangeCounts<TextCondition>(
        {}, {[](TextCondition &c) { c.match = TextMatch::Exactly; }, [](TextCondition &c) { c.pattern = "x"; }}
    );
    CheckEveryChangeCounts<TimeCondition>(
        {}, {[](TimeCondition &c) { c.begin = 1; }, [](TimeCondition &c) { c.end = 1; }}
    );
    CheckEveryChangeCounts<NumberCondition>(
        {}, {[](NumberCondition &c) { c.min = 1.0; }, [](NumberCondition &c) { c.max = 1.0; }}
    );
    CheckEveryChangeCounts<EnumerationCondition>({}, {[](EnumerationCondition &c) { c.values = {"x"}; }});
    CheckEveryChangeCounts<BooleanCondition>(
        {}, {[](BooleanCondition &c) { c.includeTrue = false; }, [](BooleanCondition &c) { c.includeFalse = false; }}
    );
    CheckEveryChangeCounts<FilterCondition>(
        {}, {[](FilterCondition &c) { c.columnKeys = {"x"}; }, [](FilterCondition &c) { c.test = BooleanCondition{}; }}
    );
}

TEST_CASE("Filter expressions differ when their nodes differ", "[filter_expression]")
{
    const FilterExpression first = ParseOrFail("a:x");
    const FilterExpression second = ParseOrFail("a:y");
    const std::vector<FilterExpression> expressions = {
        first,
        second,
        MakeAnd({first}),
        MakeAnd({second}),
        MakeOr({first}),
        MakeOr({second}),
        MakeNot(first),
        MakeNot(second),
    };
    for (std::size_t i = 0; i < expressions.size(); ++i)
    {
        for (std::size_t j = 0; j < expressions.size(); ++j)
        {
            CAPTURE(i, j);
            CHECK((expressions[i] == expressions[j]) == (i == j));
        }
    }
}
