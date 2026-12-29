/**
 * @brief A filter of the Filters menu, and how it is written in the filter expression of a view.
 *
 * A filter is one condition that either shows only the rows that match it or hides them. The expression of a view holds
 * the first kind as a condition and the second kind as a negated condition, so nothing else has to know about filters.
 * LogSession turns its filters into the expression and back with the functions here.
 */
#pragma once

#include <loglib/config/filter_expression.hpp>

#include <optional>

/** @brief A filter of the Filters menu. */
struct SessionFilter
{
    loglib::FilterCondition condition;
    /** @brief Hides the rows that match instead of the others. */
    bool hidesMatches = false;

    friend bool operator==(const SessionFilter &, const SessionFilter &) = default;
};

namespace logapp
{

/** @brief Returns the expression that selects the rows of a filter. */
[[nodiscard]] loglib::FilterExpression FilterToExpression(const SessionFilter &filter);

/**
 * @brief Returns the filter that an expression stands for, or nothing if the Filters menu cannot list it.
 *
 * That is a condition or a negated condition. Whether the condition fits the columns of a log is not checked here.
 */
[[nodiscard]] std::optional<SessionFilter> ExpressionToFilter(const loglib::FilterExpression &expression);

} // namespace logapp
