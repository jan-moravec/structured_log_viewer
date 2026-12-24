/**
 * @brief Row predicates and the evaluator that applies a filter to a table.
 *
 * The predicates here test one row: enumeration membership, a time range, a number range, a boolean, or a string match
 * supplied as a callback. A compiled filter expression combines predicates with and, or and not. FilterAcceptedRows
 * applies it to every row of a table in parallel and returns the accepted rows.
 *
 * This is part of the query module.
 */
#pragma once

#include "loglib/config/filter_expression.hpp"
#include "loglib/core/enum_dictionary.hpp"
#include "loglib/core/log_level.hpp"
#include "loglib/core/transparent_string_hash.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace loglib
{

class LogTable;

/** @brief The levels that an EnumRowPredicate accepts besides its selected values. */
struct LevelSelection
{
    std::vector<LogLevel> levels;

    /** @brief The levelMapping of the column, which ResolveLevel checks before the built-in names. */
    std::vector<std::pair<std::string, std::string>> levelMapping;
};

/**
 * @brief Accepts rows whose value in an enumeration column is one of several selected values.
 *
 * The fast path reads the cell's enumeration id and tests it in a bit set. A cell that is not encoded yet, because the
 * column has not become an enumeration, is compared as text against the selected values. The bit set is a snapshot of
 * the dictionary taken at construction, so build a new predicate when the dictionary changes. An old predicate still
 * gives correct answers: an id beyond the snapshot is rejected if every selected value was resolved, and otherwise is
 * compared as text.
 *
 * The predicate can also accept every value that names one of several levels. The bit set covers these values too, and
 * a value that is compared as text is resolved to its level.
 *
 * MatchesRow changes nothing after construction, so parallel threads may call it, even while a writer adds values to
 * the dictionary.
 */
class EnumRowPredicate
{
public:
    /**
     * @brief Builds the predicate for a column and the values to accept. The dictionary may be null if the column is
     * not an enumeration yet.
     */
    EnumRowPredicate(
        size_t columnIndex,
        std::span<const std::string_view> selectedValues,
        const EnumDictionary *dictionary,
        LevelSelection levels = {}
    );

    EnumRowPredicate(const EnumRowPredicate &) = delete;
    EnumRowPredicate &operator=(const EnumRowPredicate &) = delete;
    EnumRowPredicate(EnumRowPredicate &&) noexcept = default;
    EnumRowPredicate &operator=(EnumRowPredicate &&) noexcept = default;
    ~EnumRowPredicate() = default;

    [[nodiscard]] bool MatchesRow(const LogTable &table, size_t row) const;

    /** @brief The column this predicate tests, as a LogTable column index. */
    [[nodiscard]] size_t ColumnIndex() const noexcept
    {
        return mColumnIndex;
    }

    /**
     * @brief True if the bit set test is used: at least one selected value was found in the dictionary, or levels are
     * selected and there is a dictionary.
     */
    [[nodiscard]] bool IsFastPathArmed() const noexcept
    {
        return mFastPathArmed;
    }

private:
    [[nodiscard]] bool MatchesText(std::string_view text) const;

    size_t mColumnIndex = 0;

    LevelSelection mLevels;

    /** @brief One bit per enumeration id, set for selected values. Empty when there was no dictionary. */
    std::vector<bool> mSelectedIds;

    /**
     * @brief The selected values that were not found in the dictionary, or all of them without a dictionary. Compared
     * as text.
     */
    std::unordered_set<std::string, loglib::TransparentStringHash, loglib::TransparentStringEqual> mSelectedStrings;
    bool mFastPathArmed = false;

    /**
     * @brief True if every selected value was found in the dictionary at construction. Never true with levels, because
     * a later value can be a new spelling of one.
     */
    bool mAllResolved = false;

    /** @brief True if no value and no level was selected, so every row is rejected. */
    bool mEmptySelection = false;
};

/**
 * @brief Accepts rows whose time lies in a range. Both ends are included and are microseconds since the epoch.
 *
 * The end must not be before the epoch, and the begin must not be after the end. Check both before building the
 * predicate, because a range that breaks them can never accept a row. A begin before the epoch is fine.
 */
class TimeRangeRowPredicate
{
public:
    /** @brief Asserts begin <= end and end >= 0. */
    TimeRangeRowPredicate(size_t columnIndex, int64_t begin, int64_t end);

    [[nodiscard]] bool MatchesRow(const LogTable &table, size_t row) const;

    /** @brief The column this predicate tests, as a LogTable column index. */
    [[nodiscard]] size_t ColumnIndex() const noexcept
    {
        return mColumnIndex;
    }

private:
    size_t mColumnIndex = 0;
    int64_t mBegin = 0;
    int64_t mEnd = 0;
};

/**
 * @brief Accepts rows whose number lies in a range. Both ends are included.
 *
 * Cells that are not numbers are rejected. A missing bound means no limit. Values are compared as doubles, so integers
 * beyond 2^53 lose precision; use TimeRangeRowPredicate when exact 64-bit integers matter. A NaN cell is rejected, a
 * NaN bound counts as no limit, and an infinite bound is honored.
 */
class NumericRangeRowPredicate
{
public:
    NumericRangeRowPredicate(size_t columnIndex, std::optional<double> minValue, std::optional<double> maxValue);

    [[nodiscard]] bool MatchesRow(const LogTable &table, size_t row) const;

    /** @brief The column this predicate tests, as a LogTable column index. */
    [[nodiscard]] size_t ColumnIndex() const noexcept
    {
        return mColumnIndex;
    }

private:
    size_t mColumnIndex = 0;
    std::optional<double> mMin;
    std::optional<double> mMax;
};

/**
 * @brief Accepts rows whose boolean is true, false, or either, as selected. With neither selected every row is
 * rejected, like an enumeration predicate with no values. Cells that are not booleans are rejected.
 */
class BoolRowPredicate
{
public:
    BoolRowPredicate(size_t columnIndex, bool includeTrue, bool includeFalse);

    [[nodiscard]] bool MatchesRow(const LogTable &table, size_t row) const;

    /** @brief The column this predicate tests, as a LogTable column index. */
    [[nodiscard]] size_t ColumnIndex() const noexcept
    {
        return mColumnIndex;
    }

private:
    size_t mColumnIndex = 0;
    bool mIncludeTrue = false;
    bool mIncludeFalse = false;
};

/**
 * @brief Accepts rows whose text satisfies a function the caller supplies.
 *
 * MakeStringMatcher builds the functions for regular expressions and wildcards. Filtering calls the function from
 * several threads, so it must be safe to copy and to call concurrently.
 */
class TextRowPredicate
{
public:
    using MatchFn = std::function<bool(std::string_view)>;

    TextRowPredicate(size_t columnIndex, MatchFn match);

    [[nodiscard]] bool MatchesRow(const LogTable &table, size_t row) const;

    /** @brief The column this predicate tests, as a LogTable column index. */
    [[nodiscard]] size_t ColumnIndex() const noexcept
    {
        return mColumnIndex;
    }

private:
    size_t mColumnIndex = 0;
    MatchFn mMatch;
};

/**
 * @brief Any one of the row predicates. It is stored by value, so testing a row needs no allocation and no virtual
 * call.
 */
using RowPredicate =
    std::variant<EnumRowPredicate, TimeRangeRowPredicate, NumericRangeRowPredicate, BoolRowPredicate, TextRowPredicate>;

/** @brief Tests a row with whichever predicate the variant holds. */
[[nodiscard]] inline bool MatchesRow(const RowPredicate &predicate, const LogTable &table, size_t row)
{
    return std::visit([&table, row](const auto &concrete) { return concrete.MatchesRow(table, row); }, predicate);
}

/** @brief The column a predicate tests, as a LogTable column index. */
[[nodiscard]] inline size_t RowPredicateColumn(const RowPredicate &predicate)
{
    return std::visit([](const auto &concrete) noexcept { return concrete.ColumnIndex(); }, predicate);
}

/**
 * @brief A filter expression with its predicates already built, ready to test rows.
 *
 * It mirrors FilterExpression. Leaves hold a row predicate, and And, Or and Not nodes own their children. Each node
 * stores its estimated cost, and CompileFilter orders the children of And and Or cheapest first. It can be moved but
 * not copied. Evaluating it changes nothing, so FilterAcceptedRows may use it from many threads.
 *
 * The predicates hold column indices and the dictionaries of the table they were compiled against, which is what makes
 * them fast. Compile again after the table's columns move or change type. referencedColumns lists the columns the
 * expression uses, so a view can tell whether a change to one column affects the filter.
 */
// NOLINTBEGIN(misc-non-private-member-variables-in-classes)
struct CompiledFilterExpression
{
    struct Leaf
    {
        RowPredicate predicate;
        int estimatedCost = 0;

        Leaf() = delete;
        explicit Leaf(RowPredicate p);
    };

    struct And
    {
        std::vector<CompiledFilterExpression> children;
        int estimatedCost = 0;
    };

    struct Or
    {
        std::vector<CompiledFilterExpression> children;
        int estimatedCost = 0;
    };

    struct Not
    {
        std::unique_ptr<CompiledFilterExpression> child;
        int estimatedCost = 0;

        Not() = default;
        explicit Not(CompiledFilterExpression c);
    };

    using Node = std::variant<Leaf, And, Or, Not>;

    /** @brief The root of the expression. The default is an empty And, which matches every row. */
    Node node = And{};

    /**
     * @brief The columns the leaves test, sorted and without duplicates. A view can use them to tell whether a change
     * to a column affects the filter.
     */
    std::vector<size_t> referencedColumns;

    [[nodiscard]] int EstimatedCost() const noexcept;

    CompiledFilterExpression() = default;
    CompiledFilterExpression(const CompiledFilterExpression &) = delete;
    CompiledFilterExpression &operator=(const CompiledFilterExpression &) = delete;
    CompiledFilterExpression(CompiledFilterExpression &&) noexcept = default;
    CompiledFilterExpression &operator=(CompiledFilterExpression &&) noexcept = default;
};
// NOLINTEND(misc-non-private-member-variables-in-classes)

/**
 * @brief Tests one row against an expression.
 *
 * An empty And accepts, an empty Or rejects, and Not inverts. And and Or stop at the first child that decides the
 * result, and the children are already ordered cheapest first.
 */
[[nodiscard]] bool EvaluateExpression(const CompiledFilterExpression &expression, const LogTable &table, size_t row);

/** @brief True if the expression is an empty And, which accepts every row. */
[[nodiscard]] bool AcceptsEverything(const CompiledFilterExpression &expression) noexcept;

/**
 * @brief Tests every row of the table in parallel and returns the accepted rows in ascending order.
 *
 * It uses one of two methods for each call:
 *
 * - Row by row, the default: worker threads call EvaluateExpression for their share of the rows.
 * - Bit sets, for expressions with an Or or a Not and at least two leaves, or at least four leaves in all, as long as
 *   the bit sets need at most 512 MiB. Each distinct leaf is evaluated once into a packed bit set, and the tree is
 *   then combined with word-wide AND, OR and NOT. A flat And never uses it, because stopping early is cheaper.
 *
 * Each worker collects its own results and the calls combine and sort them. Every predicate is only read.
 */
[[nodiscard]] std::vector<size_t> FilterAcceptedRows(const LogTable &table, const CompiledFilterExpression &expression);

} // namespace loglib
