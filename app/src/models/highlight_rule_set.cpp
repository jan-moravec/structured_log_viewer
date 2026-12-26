#include "models/highlight_rule_set.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/query/filter_compile.hpp>

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>

#include <QDebug>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

/**
 * A rule with its compiled condition.
 *
 * The predicate owns everything it needs, such as a regular expression. The type is defined here to keep it out of the
 * header.
 */
struct HighlightRuleSet::CompiledRule
{
    // NOLINTNEXTLINE(misc-non-private-member-variables-in-classes)
    loglib::RowPredicate predicate;

    explicit CompiledRule(loglib::RowPredicate p)
        : predicate(std::move(p))
    {
    }
};

namespace
{

/** Stands in mRowMatch for a row without a rule. */
constexpr std::int16_t NO_MATCH = -1;

} // namespace

HighlightRuleSet::HighlightRuleSet(QObject *parent)
    : QObject(parent)
{
}

HighlightRuleSet::~HighlightRuleSet() = default;

const std::vector<loglib::HighlightRule> &HighlightRuleSet::Rules() const noexcept
{
    return mRules;
}

std::optional<std::size_t> HighlightRuleSet::LastMatchFor(std::size_t sourceRow) const noexcept
{
    if (sourceRow >= mRowMatch.size())
    {
        return std::nullopt;
    }
    const std::int16_t match = mRowMatch[sourceRow];
    if (match < 0)
    {
        return std::nullopt;
    }
    return static_cast<std::size_t>(match);
}

std::size_t HighlightRuleSet::InactiveCount() const noexcept
{
    return mInactiveCount;
}

bool HighlightRuleSet::Empty() const noexcept
{
    return mRules.empty();
}

bool HighlightRuleSet::HasActiveRules() const noexcept
{
    return mActiveCount > 0;
}

const std::vector<int> &HighlightRuleSet::ResolvedColumnsForTest() const noexcept
{
    return mResolvedColumn;
}

int HighlightRuleSet::ResolveColumnByKeys(
    const std::vector<std::string> &keys, const std::vector<loglib::Column> &columns
) noexcept
{
    // Thin wrapper over the shared factory helper so the public
    // static entry point stays stable for callers / tests.
    const std::optional<std::size_t> column = loglib::FindColumnByKeys(keys, columns);
    return column.has_value() ? static_cast<int>(*column) : -1;
}

std::optional<HighlightRuleSet::CompiledRule> HighlightRuleSet::CompileRule(
    const loglib::HighlightRule &rule, int resolvedColumn, const loglib::LogTable *table
)
{
    if (!rule.enabled || resolvedColumn < 0)
    {
        return std::nullopt;
    }
    // The filters compile their conditions with the same function, so a rule and a filter with the same condition match
    // the same rows.
    if (table == nullptr)
    {
        return std::nullopt;
    }
    auto predicate = loglib::CompileCondition(rule.condition, *table);
    if (!predicate.has_value())
    {
        return std::nullopt;
    }
    return CompiledRule{std::move(*predicate)};
}

void HighlightRuleSet::RecompileAll(const std::vector<loglib::Column> &columns, const loglib::LogTable *table)
{
    // The index of a rule has to fit the two bytes of mRowMatch. Ignore the rules beyond that and say so.
    if (mRules.size() > static_cast<std::size_t>(std::numeric_limits<std::int16_t>::max()))
    {
        qWarning(
            "HighlightRuleSet: %zu rules exceeds the int16_t match-cache limit; "
            "truncating to %d. Extra rules will be ignored.",
            mRules.size(),
            std::numeric_limits<std::int16_t>::max()
        );
        mRules.resize(static_cast<std::size_t>(std::numeric_limits<std::int16_t>::max()));
    }
    mCompiled.clear();
    mResolvedColumn.clear();
    mCompiled.reserve(mRules.size());
    mResolvedColumn.reserve(mRules.size());
    std::size_t inactive = 0;
    std::size_t active = 0;
    for (const auto &rule : mRules)
    {
        const int resolved = ResolveColumnByKeys(rule.condition.columnKeys, columns);
        mResolvedColumn.push_back(resolved);
        auto compiled = CompileRule(rule, resolved, table);
        if (compiled.has_value())
        {
            mCompiled.push_back(std::make_unique<CompiledRule>(std::move(*compiled)));
            ++active;
        }
        else
        {
            mCompiled.push_back(nullptr);
            ++inactive;
        }
    }
    mInactiveCount = inactive;
    mActiveCount = active;
}

void HighlightRuleSet::EvaluateRows(const loglib::LogTable &table, std::size_t first, std::size_t last)
{
    if (mCompiled.empty() || first > last || last >= mRowMatch.size())
    {
        return;
    }
    // Last-match-wins: walk rules from the back and take the first
    // hit per row. Row-outer / rule-inner keeps per-rule state hot
    // in cache; revisit under the perf harness if that flips.
    for (std::size_t row = first; row <= last; ++row)
    {
        std::int16_t match = NO_MATCH;
        for (std::size_t i = mCompiled.size(); i-- > 0;)
        {
            const auto &compiled = mCompiled[i];
            if (compiled == nullptr)
            {
                continue;
            }
            if (loglib::MatchesRow(compiled->predicate, table, row))
            {
                match = static_cast<std::int16_t>(i);
                break;
            }
        }
        mRowMatch[row] = match;
    }
}

void HighlightRuleSet::RebuildAllMatches(const loglib::LogTable &table)
{
    const std::size_t rowCount = table.RowCount();
    mRowMatch.assign(rowCount, NO_MATCH);
    if (mCompiled.empty() || mActiveCount == 0 || rowCount == 0)
    {
        return;
    }
    EvaluateRows(table, 0, rowCount - 1);
}

void HighlightRuleSet::SetRules(
    std::vector<loglib::HighlightRule> rules, const std::vector<loglib::Column> &columns, const loglib::LogTable *table
)
{
    mRules = std::move(rules);
    RecompileAll(columns, table);
    // Update the matches first, so that listeners of rulesChanged read the new ones.
    if (table != nullptr)
    {
        RebuildAllMatches(*table);
    }
    else
    {
        mRowMatch.clear();
    }
    emit rulesChanged(mInactiveCount);
    emit matchesChanged();
}

void HighlightRuleSet::RebindColumns(const std::vector<loglib::Column> &columns, const loglib::LogTable *table)
{
    if (mRules.empty())
    {
        // Fast path: nothing to recompile. Still reset the caches
        // in case a prior state left them populated.
        mCompiled.clear();
        mResolvedColumn.clear();
        mInactiveCount = 0;
        mActiveCount = 0;
        return;
    }
    RecompileAll(columns, table);
    // Update the matches first, as in SetRules.
    if (table != nullptr)
    {
        RebuildAllMatches(*table);
    }
    emit rulesChanged(mInactiveCount);
    if (table != nullptr)
    {
        emit matchesChanged();
    }
}

void HighlightRuleSet::OnRowsAppended(const loglib::LogTable &table, std::size_t firstNewRow, std::size_t lastNewRow)
{
    if (mRules.empty() || mActiveCount == 0)
    {
        // Keep the cache size in sync even when no rule is active.
        const std::size_t rowCount = table.RowCount();
        if (rowCount > mRowMatch.size())
        {
            mRowMatch.resize(rowCount, NO_MATCH);
        }
        return;
    }
    if (firstNewRow > lastNewRow)
    {
        return;
    }
    // Grow the cache before evaluating (EvaluateRows requires it).
    if (lastNewRow >= mRowMatch.size())
    {
        mRowMatch.resize(lastNewRow + 1, NO_MATCH);
    }
    EvaluateRows(table, firstNewRow, lastNewRow);
    emit matchesChanged();
}

void HighlightRuleSet::OnRowsEvicted(std::size_t first, std::size_t last)
{
    if (first > last || mRowMatch.empty() || first >= mRowMatch.size())
    {
        return;
    }
    // Clamp so a spurious over-run doesn't wild-erase.
    const std::size_t clampedLast = std::min(last, mRowMatch.size() - 1);
    mRowMatch.erase(
        mRowMatch.begin() + static_cast<std::ptrdiff_t>(first),
        mRowMatch.begin() + static_cast<std::ptrdiff_t>(clampedLast + 1)
    );
    // The view repaints because of the removed rows, so matchesChanged is not needed.
}

void HighlightRuleSet::ClearMatches()
{
    if (mRowMatch.empty())
    {
        return;
    }
    mRowMatch.clear();
    emit matchesChanged();
}
