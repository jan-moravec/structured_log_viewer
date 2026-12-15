#include "loglib/query/internal/row_filter_cost.hpp"

#include <type_traits>
#include <variant>

namespace loglib
{

namespace internal
{

// The relative cost of a string leaf, which is the most expensive kind.
constexpr int STRING_LEAF_COST = 10;

/** The predicate variant always holds a value, so the visit cannot throw. */
// NOLINTNEXTLINE(bugprone-exception-escape)
int EstimatedLeafCost(const RowPredicate &predicate) noexcept
{
    // Relative weights, described in query/internal/row_filter_cost.hpp. A boolean leaf is cheapest, so it runs first
    // in an And, and a string leaf runs last.
    return std::visit(
        [](const auto &concrete) noexcept -> int {
            using T = std::decay_t<decltype(concrete)>;
            if constexpr (std::is_same_v<T, BoolRowPredicate>)
            {
                return 1;
            }
            else if constexpr (std::is_same_v<T, EnumRowPredicate>)
            {
                return 2;
            }
            else if constexpr (std::is_same_v<T, TimeRangeRowPredicate>)
            {
                return 3;
            }
            else if constexpr (std::is_same_v<T, NumericRangeRowPredicate>)
            {
                return 4;
            }
            else
            {
                // TextRowPredicate: regex / UTF-8 walk.
                return STRING_LEAF_COST;
            }
        },
        predicate
    );
}

} // namespace internal

} // namespace loglib
