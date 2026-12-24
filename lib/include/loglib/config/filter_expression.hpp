/**
 * @brief Filter conditions and the boolean tree that combines them.
 *
 * A FilterCondition tests one column. A FilterExpression combines conditions with And, Or and Not. A condition refers
 * to its column by key, not by position, so it keeps working when columns are moved or added. Highlight rules hold the
 * same condition. Compiling a condition or an expression into something fast to run is the job of the query module.
 *
 * This is part of the config module.
 */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace loglib
{

/**
 * @brief How a text condition compares text. The query language writes ~ for RegularExpression, = for Exactly, : for
 * Contains and % for Wildcard.
 */
enum class TextMatch
{
    Exactly,
    Contains,
    RegularExpression,
    Wildcard,
};

/**
 * @brief Compares the text of a cell with a pattern. An empty pattern makes the condition do nothing, except for
 * Exactly, which then finds empty cells.
 */
struct TextCondition
{
    TextMatch match = TextMatch::Contains;
    std::string pattern;

    friend bool operator==(const TextCondition &, const TextCondition &) = default;
};

/**
 * @brief Keeps the rows whose time lies between begin and end, as microseconds since the epoch in UTC. Both bounds are
 * included and a missing bound means no limit. With neither bound the condition does nothing. A range that ends before
 * it begins or before the epoch rejects every row.
 */
struct TimeCondition
{
    std::optional<std::int64_t> begin;
    std::optional<std::int64_t> end;

    friend bool operator==(const TimeCondition &, const TimeCondition &) = default;
};

/**
 * @brief Keeps the rows of an Integer, Floating or Number column whose value lies between min and max. Both bounds are
 * included and a missing bound means no limit. With neither bound the condition does nothing.
 */
struct NumberCondition
{
    std::optional<double> min;
    std::optional<double> max;

    friend bool operator==(const NumberCondition &, const NumberCondition &) = default;
};

/**
 * @brief Keeps the rows that hold one of the selected values of an Enumeration or Level column. With no values the
 * condition does nothing.
 *
 * In a column that can hold levels, as MayHoldLevels tells, a value that names a level stands for the level. It selects
 * every spelling of it, whatever type the column has at the moment, so a filter on Error keeps its meaning while a live
 * stream changes the type of the column. Any other value stands for itself.
 */
struct EnumerationCondition
{
    std::vector<std::string> values;

    /**
     * @brief True if the values were picked from the raw values of an Enumeration column, where info and INFO are two
     * choices. A value that names a level then stands for the level only while the column is a Level column.
     */
    bool exactValues = false;

    friend bool operator==(const EnumerationCondition &, const EnumerationCondition &) = default;
};

/**
 * @brief Keeps the rows of a Boolean column that are true, false or either. With neither selected the condition does
 * nothing.
 */
struct BooleanCondition
{
    bool includeTrue = true;
    bool includeFalse = true;

    friend bool operator==(const BooleanCondition &, const BooleanCondition &) = default;
};

/**
 * @brief A test on the cells of a single column.
 *
 * A condition finds its column by columnKeys, which are matched against Column::keys, so it keeps working when columns
 * are moved or added. Filters and highlight rules use the same condition. A condition without keys does nothing. The
 * test says which kind of condition it is and holds only the values of that kind.
 */
struct FilterCondition
{
    /**
     * @brief The keys of the column to test, matched as a subset of Column::keys. Usually one key. Several keys select
     * a column that is a combination of keys.
     */
    std::vector<std::string> columnKeys;

    /** @brief What to test. The default is a text condition with an empty pattern, which does nothing. */
    std::variant<TextCondition, TimeCondition, NumberCondition, EnumerationCondition, BooleanCondition> test;

    friend bool operator==(const FilterCondition &, const FilterCondition &) = default;
};

/**
 * @brief A tree of conditions that says which rows the user wants to see.
 *
 * A node is one of:
 * - Leaf: one FilterCondition.
 * - And: accepts a row when every child does. An empty And accepts every row, and it is the default.
 * - Or: accepts a row when any child does. An empty Or accepts no row.
 * - Not: accepts a row when its child rejects it.
 *
 * The child of a Not is held by pointer so the type can contain itself and still be moved.
 */
// NOLINTBEGIN(misc-non-private-member-variables-in-classes,misc-no-recursion)
struct FilterExpression
{
    /** @brief A single condition. */
    struct Leaf
    {
        FilterCondition condition;

        friend bool operator==(const Leaf &, const Leaf &) = default;
    };

    /** @brief Accepts a row when every child does. No children accepts every row. */
    struct And
    {
        std::vector<FilterExpression> children;

        friend bool operator==(const And &, const And &) = default;
    };

    /** @brief Accepts a row when any child does. No children accepts no row. */
    struct Or
    {
        std::vector<FilterExpression> children;

        friend bool operator==(const Or &, const Or &) = default;
    };

    /**
     * @brief Inverts one child. The child is set once the node is built. A null child, which only tests can create,
     * counts as match-all.
     */
    struct Not
    {
        std::unique_ptr<FilterExpression> child;

        Not() = default;
        explicit Not(FilterExpression c)
            : child(std::make_unique<FilterExpression>(std::move(c)))
        {
        }
        Not(const Not &other)
            : child(other.child ? std::make_unique<FilterExpression>(*other.child) : nullptr)
        {
        }
        Not &operator=(const Not &other)
        {
            if (this != &other)
            {
                child = other.child ? std::make_unique<FilterExpression>(*other.child) : nullptr;
            }
            return *this;
        }
        Not(Not &&) noexcept = default;
        Not &operator=(Not &&) noexcept = default;
        ~Not() = default;

        friend bool operator==(const Not &lhs, const Not &rhs)
        {
            if (lhs.child == nullptr && rhs.child == nullptr)
            {
                return true;
            }
            if (lhs.child == nullptr || rhs.child == nullptr)
            {
                return false;
            }
            return *lhs.child == *rhs.child;
        }
    };

    /** @brief The node. The default is an empty And, which accepts every row. */
    std::variant<Leaf, And, Or, Not> node = And{};

    friend bool operator==(const FilterExpression &, const FilterExpression &) = default;
};
// NOLINTEND(misc-non-private-member-variables-in-classes,misc-no-recursion)

/** @brief True if the expression is an empty And, which accepts every row. */
[[nodiscard]] inline bool AcceptsEverything(const FilterExpression &expr) noexcept
{
    const auto *asAnd = std::get_if<FilterExpression::And>(&expr.node);
    return asAnd != nullptr && asAnd->children.empty();
}

/** @brief Builders for the node kinds of a FilterExpression, so that callers do not set the variant by hand. */
[[nodiscard]] inline FilterExpression MakeLeaf(FilterCondition condition)
{
    FilterExpression expr;
    expr.node = FilterExpression::Leaf{std::move(condition)};
    return expr;
}

[[nodiscard]] inline FilterExpression MakeAnd(std::vector<FilterExpression> children)
{
    FilterExpression expr;
    expr.node = FilterExpression::And{std::move(children)};
    return expr;
}

[[nodiscard]] inline FilterExpression MakeOr(std::vector<FilterExpression> children)
{
    FilterExpression expr;
    expr.node = FilterExpression::Or{std::move(children)};
    return expr;
}

[[nodiscard]] inline FilterExpression MakeNot(FilterExpression child)
{
    FilterExpression expr;
    expr.node = FilterExpression::Not{std::move(child)};
    return expr;
}

} // namespace loglib
