#include "loglib/query/filter_compile.hpp"

#include "loglib/config/filter_expression.hpp"
#include "loglib/core/enum_dictionary.hpp"
#include "loglib/core/log_level.hpp"
#include "loglib/query/internal/log_string_matcher.hpp"
#include "loglib/query/row_filter.hpp"
#include "loglib/table/log_table.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace loglib
{

namespace
{

/** What building a predicate needs besides the condition. The column is already found. */
struct ResolvedColumn
{
    std::size_t index;
    const std::vector<loglib::Column> *columns;
    const loglib::LogTable *table;
};

std::optional<loglib::RowPredicate> CompileTest(const loglib::TimeCondition &test, const ResolvedColumn &column)
{
    // At least one bound required; INT64 sentinels fill the open side so the visitor stays a simple >= / <= pair.
    if (!test.begin.has_value() && !test.end.has_value())
    {
        return std::nullopt;
    }
    const std::int64_t begin = test.begin.value_or(std::numeric_limits<std::int64_t>::min());
    const std::int64_t end = test.end.value_or(std::numeric_limits<std::int64_t>::max());
    // A range that ends before the epoch or before it begins can never match, and the time predicate does not take it.
    // A saved filter can still hold one, so it gets a predicate that rejects every row. Dropping the leaf instead would
    // make it match every row.
    if (end < 0 || begin > end)
    {
        return loglib::RowPredicate{
            std::in_place_type<loglib::BoolRowPredicate>, column.index, /*includeTrue=*/false, /*includeFalse=*/false
        };
    }
    return loglib::RowPredicate{std::in_place_type<loglib::TimeRangeRowPredicate>, column.index, begin, end};
}

std::optional<loglib::RowPredicate> CompileTest(const loglib::NumberCondition &test, const ResolvedColumn &column)
{
    if (!test.min.has_value() && !test.max.has_value())
    {
        return std::nullopt;
    }
    return loglib::RowPredicate{std::in_place_type<loglib::NumericRangeRowPredicate>, column.index, test.min, test.max};
}

std::optional<loglib::RowPredicate> CompileTest(const loglib::BooleanCondition &test, const ResolvedColumn &column)
{
    if (!test.includeTrue && !test.includeFalse)
    {
        return std::nullopt;
    }
    return loglib::RowPredicate{
        std::in_place_type<loglib::BoolRowPredicate>, column.index, test.includeTrue, test.includeFalse
    };
}

std::optional<loglib::RowPredicate> CompileTest(const loglib::EnumerationCondition &test, const ResolvedColumn &column)
{
    if (test.values.empty())
    {
        return std::nullopt;
    }
    const loglib::EnumDictionary *dictionary = column.table->ResolveEnumColumn(column.index).dictionary;
    // Level columns store canonical names ("Info", ...); expand via LevelRankCache so a rule saved as Info matches
    // INFO, warning, or any levelMapping alias. A name that is no level stands for itself, so a filter on an odd value
    // still works after an enumeration has become a level column. EnumRowPredicate deep-copies the views before these
    // scaffolding vectors go out of scope.
    std::vector<std::string> expandedStorage;
    std::vector<std::string_view> selectedViews;
    const bool isLevelColumn =
        column.index < column.columns->size() && (*column.columns)[column.index].type == loglib::ColumnType::Level;
    if (isLevelColumn)
    {
        const std::vector<loglib::LogLevel> *ranks = column.table->LevelRankCache(column.index);
        if (ranks == nullptr || dictionary == nullptr)
        {
            // Column not promoted yet; rebuild on next Grew.
            return std::nullopt;
        }
        std::unordered_set<loglib::LogLevel> selectedLevels;
        selectedLevels.reserve(test.values.size());
        for (const std::string &name : test.values)
        {
            if (auto level = loglib::ResolveLevel(name, (*column.columns)[column.index].levelMapping);
                level.has_value())
            {
                selectedLevels.insert(*level);
            }
            else
            {
                expandedStorage.push_back(name);
            }
        }
        expandedStorage.reserve(expandedStorage.size() + ranks->size());
        for (std::size_t valueId = 0; valueId < ranks->size(); ++valueId)
        {
            if (selectedLevels.contains((*ranks)[valueId]))
            {
                expandedStorage.emplace_back(dictionary->Resolve(static_cast<loglib::EnumValueId>(valueId)));
            }
        }
        // With no matching dictionary entry (a rule for Trace when the data has only Info/Warn) the selection is
        // empty, which rejects every row until a later rebuild sees that level.
        selectedViews.assign(expandedStorage.begin(), expandedStorage.end());
    }
    else
    {
        selectedViews.assign(test.values.begin(), test.values.end());
    }
    return loglib::RowPredicate{
        std::in_place_type<loglib::EnumRowPredicate>,
        column.index,
        std::span<const std::string_view>(selectedViews),
        dictionary
    };
}

std::optional<loglib::RowPredicate> CompileTest(const loglib::TextCondition &test, const ResolvedColumn &column)
{
    // Reject empty needles for non-Exactly match kinds: an empty Contains / Wildcard / RegularExpression matches every
    // row and would silently blank / paint the whole view. Exactly "" is genuinely useful (match empty column values),
    // so allow it.
    if (test.pattern.empty() && test.match != loglib::TextMatch::Exactly)
    {
        return std::nullopt;
    }
    return loglib::RowPredicate{
        std::in_place_type<loglib::TextRowPredicate>,
        column.index,
        internal::MakeStringMatcher(test.pattern, test.match)
    };
}

/** Builds the predicate of a condition whose column is already found. */
std::optional<loglib::RowPredicate> CompileResolved(const loglib::FilterCondition &rule, const ResolvedColumn &column)
{
    return std::visit([&column](const auto &test) { return CompileTest(test, column); }, rule.test);
}

// NOLINTNEXTLINE(misc-no-recursion)
void CollectFilterProblems(
    const loglib::FilterExpression &expr, const std::vector<loglib::Column> &columns, std::vector<std::string> &out
)
{
    using Node = loglib::FilterExpression;
    std::visit(
        // NOLINTNEXTLINE(misc-no-recursion)
        [&columns, &out](const auto &n) {
            using T = std::decay_t<decltype(n)>;
            if constexpr (std::is_same_v<T, Node::Leaf>)
            {
                if (!n.condition.columnKeys.empty() && !FindColumnByKeys(n.condition.columnKeys, columns).has_value())
                {
                    out.push_back("unknown column '" + n.condition.columnKeys.front() + "'");
                }
                if (const auto *text = std::get_if<loglib::TextCondition>(&n.condition.test))
                {
                    if (auto problem = internal::StringPatternProblem(text->pattern, text->match))
                    {
                        out.push_back(std::move(*problem));
                    }
                }
            }
            else if constexpr (std::is_same_v<T, Node::Not>)
            {
                if (n.child != nullptr)
                {
                    CollectFilterProblems(*n.child, columns, out);
                }
            }
            else
            {
                for (const auto &child : n.children)
                {
                    CollectFilterProblems(child, columns, out);
                }
            }
        },
        expr.node
    );
}

/**
 * Compiles one node of the tree. It returns nothing when the node is absent, which means it puts no constraint on the
 * rows.
 *
 * And and Or drop their absent children, and are absent themselves when every child is. An And that has no children in
 * the input stays, and matches every row. Not is absent when its child is.
 *
 * A leaf is absent for reasons that usually pass: its column keys are not resolved yet, its level column is not
 * promoted yet, or its payload was edited to nothing. Treating such a leaf as matching nothing would blank the view
 * during a stream with no cue. Dropping it accepts too many rows for a moment, and the next rebuild after the enum
 * columns change corrects it. A leaf that can never match, such as a time range that ends before it begins, is not
 * absent: it compiles to a predicate that rejects every row.
 *
 * Not over an absent child is absent, not match-all. Inside an Or, match-all would accept every row: svc:auth OR NOT
 * missing:x would show the whole table.
 */
// NOLINTNEXTLINE(misc-no-recursion)
std::optional<loglib::CompiledFilterExpression> CompileNode(
    const loglib::FilterExpression &expr,
    const std::vector<loglib::Column> &columns,
    const loglib::LogTable &table,
    std::vector<std::size_t> &referencedColumns
)
{
    using Node = loglib::FilterExpression;
    return std::visit(
        // NOLINTNEXTLINE(misc-no-recursion)
        [&columns, &table, &referencedColumns](const auto &n) -> std::optional<loglib::CompiledFilterExpression> {
            using T = std::decay_t<decltype(n)>;
            if constexpr (std::is_same_v<T, Node::Leaf>)
            {
                const std::optional<std::size_t> resolved = FindColumnByKeys(n.condition.columnKeys, columns);
                if (!resolved.has_value())
                {
                    return std::nullopt;
                }
                auto predicate =
                    CompileResolved(n.condition, {.index = *resolved, .columns = &columns, .table = &table});
                if (!predicate.has_value())
                {
                    return std::nullopt;
                }
                referencedColumns.push_back(*resolved);
                loglib::CompiledFilterExpression compiled;
                compiled.node = loglib::CompiledFilterExpression::Leaf{std::move(*predicate)};
                return compiled;
            }
            else if constexpr (std::is_same_v<T, Node::And>)
            {
                loglib::CompiledFilterExpression::And andNode;
                andNode.children.reserve(n.children.size());
                bool anyChild = false;
                for (const auto &child : n.children)
                {
                    auto compiledChild = CompileNode(child, columns, table, referencedColumns);
                    if (compiledChild.has_value())
                    {
                        andNode.children.push_back(std::move(*compiledChild));
                        anyChild = true;
                    }
                    // Absent -> drop (identity of And is match-all).
                }
                // The input had children but all of them compiled to absent, so the whole And is absent and not
                // match-all. Otherwise NOT of an all-absent And would compile to Not of an empty And, which is
                // match-none, and blank the view (see the design note above). An input And without children was
                // deliberately match-all and stays that way.
                if (!anyChild && !n.children.empty())
                {
                    return std::nullopt;
                }
                // Cheap-first: short-circuit reject fires ASAP.
                std::ranges::sort(
                    andNode.children,
                    [](const loglib::CompiledFilterExpression &a, const loglib::CompiledFilterExpression &b) {
                        return a.EstimatedCost() < b.EstimatedCost();
                    }
                );
                int cost = 0;
                for (const auto &child : andNode.children)
                {
                    cost += child.EstimatedCost();
                }
                andNode.estimatedCost = cost;
                loglib::CompiledFilterExpression compiled;
                compiled.node = std::move(andNode);
                return compiled;
            }
            else if constexpr (std::is_same_v<T, Node::Or>)
            {
                loglib::CompiledFilterExpression::Or orNode;
                orNode.children.reserve(n.children.size());
                bool anyChild = false;
                for (const auto &child : n.children)
                {
                    auto compiledChild = CompileNode(child, columns, table, referencedColumns);
                    if (compiledChild.has_value())
                    {
                        orNode.children.push_back(std::move(*compiledChild));
                        anyChild = true;
                    }
                    // An absent child is dropped, which narrows the Or: the dropped branch admits no rows.
                }
                if (!anyChild)
                {
                    // Nothing to disjoin, so the Or is absent too. See the note above, and do not fold to match-none.
                    return std::nullopt;
                }
                // Cheap-first: short-circuit accept fires ASAP.
                std::ranges::sort(
                    orNode.children,
                    [](const loglib::CompiledFilterExpression &a, const loglib::CompiledFilterExpression &b) {
                        return a.EstimatedCost() < b.EstimatedCost();
                    }
                );
                // The cost of an Or is the minimum of its children, because it exits early on the cheapest accepting
                // leaf. It is only an ordering hint.
                int cost = std::numeric_limits<int>::max();
                for (const auto &child : orNode.children)
                {
                    cost = std::min(cost, child.EstimatedCost());
                }
                orNode.estimatedCost = cost;
                loglib::CompiledFilterExpression compiled;
                compiled.node = std::move(orNode);
                return compiled;
            }
            else
            {
                // Not.
                if (n.child == nullptr)
                {
                    // An explicit empty NOT, as a hand-edited configuration can hold, although the MakeNot factory
                    // always seeds the child. NOT of an empty tree is NOT of match-none, which is match-all. This
                    // matches how EvaluateExpression handles a null child, so callers that build a compiled Not
                    // directly (tests, benchmarks) see the same verdict per row as callers that go through
                    // CompileFilter. It is not the same case as the branch below. A null child is a structural anomaly,
                    // because the user wrote nothing. An absent child is a leaf that cannot be resolved for now, and
                    // folding it to match-all would over-accept inside a sibling Or.
                    return loglib::CompiledFilterExpression{};
                }
                auto compiledChild = CompileNode(*n.child, columns, table, referencedColumns);
                if (!compiledChild.has_value())
                {
                    // Nothing to invert, so the result is absent. NOT of absent is absent, deliberately not match-all
                    // (see the note above).
                    return std::nullopt;
                }
                loglib::CompiledFilterExpression compiled;
                compiled.node = loglib::CompiledFilterExpression::Not{std::move(*compiledChild)};
                return compiled;
            }
        },
        expr.node
    );
}

} // namespace

std::optional<loglib::RowPredicate> CompileCondition(
    const loglib::FilterCondition &condition, const loglib::LogTable &table
)
{
    const auto &columns = table.Layout().Columns();
    const std::optional<std::size_t> column = FindColumnByKeys(condition.columnKeys, columns);
    if (!column.has_value())
    {
        return std::nullopt;
    }
    return CompileResolved(condition, {.index = *column, .columns = &columns, .table = &table});
}

std::vector<std::string> FindFilterProblems(
    const loglib::FilterExpression &expression, const loglib::ColumnLayout &layout
)
{
    std::vector<std::string> problems;
    CollectFilterProblems(expression, layout.Columns(), problems);
    return problems;
}

loglib::CompiledFilterExpression CompileFilter(
    const loglib::FilterExpression &expression, const loglib::LogTable &table
)
{
    std::vector<std::size_t> referencedColumns;
    auto compiled = CompileNode(expression, table.Layout().Columns(), table, referencedColumns);
    loglib::CompiledFilterExpression result;
    if (compiled.has_value())
    {
        result = std::move(*compiled);
    }
    std::ranges::sort(referencedColumns);
    referencedColumns.erase(std::unique(referencedColumns.begin(), referencedColumns.end()), referencedColumns.end());
    result.referencedColumns = std::move(referencedColumns);
    return result;
}

std::vector<std::string> RawValuesOfLevels(
    const std::vector<std::string> &names,
    const loglib::Column &column,
    const std::unordered_map<loglib::LogLevel, std::vector<std::string>> &rawValues
)
{
    std::vector<std::string> values;
    for (const std::string &name : names)
    {
        const std::optional<loglib::LogLevel> level = loglib::ResolveLevel(name, column.levelMapping);
        const auto raw = level.has_value() ? rawValues.find(*level) : rawValues.end();
        if (raw == rawValues.end())
        {
            values.push_back(name);
            continue;
        }
        values.insert(values.end(), raw->second.begin(), raw->second.end());
    }
    std::ranges::sort(values);
    const auto duplicates = std::ranges::unique(values);
    values.erase(duplicates.begin(), duplicates.end());
    return values;
}

// NOLINTNEXTLINE(misc-no-recursion)
void ReplaceLevelNames(
    loglib::FilterExpression &expression,
    const loglib::ColumnLayout &layout,
    std::size_t column,
    const std::unordered_map<loglib::LogLevel, std::vector<std::string>> &rawValues
)
{
    using Node = loglib::FilterExpression;
    std::visit(
        // NOLINTNEXTLINE(misc-no-recursion)
        [&](auto &node) {
            using T = std::decay_t<decltype(node)>;
            if constexpr (std::is_same_v<T, Node::Leaf>)
            {
                auto *const selection = std::get_if<loglib::EnumerationCondition>(&node.condition.test);
                if (selection != nullptr && FindColumnByKeys(node.condition.columnKeys, layout.Columns()) == column)
                {
                    selection->values = RawValuesOfLevels(selection->values, layout.Columns()[column], rawValues);
                }
            }
            else if constexpr (std::is_same_v<T, Node::Not>)
            {
                if (node.child != nullptr)
                {
                    ReplaceLevelNames(*node.child, layout, column, rawValues);
                }
            }
            else
            {
                for (loglib::FilterExpression &child : node.children)
                {
                    ReplaceLevelNames(child, layout, column, rawValues);
                }
            }
        },
        expression.node
    );
}

} // namespace loglib
