/**
 * @brief Filters the rows of a LogFilterModel by a list of predicates.
 *
 * The program compiles the filters of a session into one expression. A test of the model or of a view only needs some
 * rows to disappear, so it gives the predicates here, without a session and without the filter editor.
 */
#pragma once

#include "models/log_filter_model.hpp"

#include <loglib/query/row_filter.hpp>

#include <algorithm>
#include <ranges>
#include <utility>
#include <vector>

using namespace logapp;

namespace apptest_support
{

/** @brief Shows the rows that pass all the rules. Without rules it shows every row. */
inline void SetFilterRules(LogFilterModel &model, std::vector<loglib::RowPredicate> rules)
{
    loglib::CompiledFilterExpression compiled;
    loglib::CompiledFilterExpression::And all;
    for (loglib::RowPredicate &rule : rules)
    {
        compiled.referencedColumns.push_back(loglib::RowPredicateColumn(rule));
        loglib::CompiledFilterExpression child;
        child.node = loglib::CompiledFilterExpression::Leaf{std::move(rule)};
        all.children.push_back(std::move(child));
    }
    std::ranges::sort(compiled.referencedColumns);
    const auto repeated = std::ranges::unique(compiled.referencedColumns);
    compiled.referencedColumns.erase(repeated.begin(), repeated.end());
    compiled.node = std::move(all);
    model.SetFilterExpression(std::move(compiled));
}

} // namespace apptest_support
