#include "session/session_filter.hpp"

#include <variant>

namespace logapp
{

loglib::FilterExpression FilterToExpression(const SessionFilter &filter)
{
    loglib::FilterExpression leaf = loglib::MakeLeaf(filter.condition);
    return filter.hidesMatches ? loglib::MakeNot(std::move(leaf)) : leaf;
}

std::optional<SessionFilter> ExpressionToFilter(const loglib::FilterExpression &expression)
{
    if (const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&expression.node))
    {
        return SessionFilter{.condition = leaf->condition};
    }
    const auto *negation = std::get_if<loglib::FilterExpression::Not>(&expression.node);
    if (negation == nullptr || negation->child == nullptr)
    {
        return std::nullopt;
    }
    const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&negation->child->node);
    if (leaf == nullptr)
    {
        return std::nullopt;
    }
    return SessionFilter{.condition = leaf->condition, .hidesMatches = true};
}

} // namespace logapp
