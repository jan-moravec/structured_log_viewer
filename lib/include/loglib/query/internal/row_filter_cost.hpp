/**
 * @brief Ranks row predicates by how expensive they are to run.
 *
 * A compiled filter expression orders the children of an And or an Or by cost, so that a cheap test can decide a row
 * before an expensive one runs. The ranking is a detail of that ordering and no caller of the library needs it.
 *
 * This is part of the query module.
 */
#pragma once

#include "loglib/query/row_filter.hpp"

namespace loglib::internal
{

/**
 * @brief A relative cost for testing one row with this predicate, used to try cheap tests first.
 *
 * The numbers have no unit and only their order matters: Boolean 1, Enumeration 2, Time 3, Numeric 4 and String 10.
 */
[[nodiscard]] int EstimatedLeafCost(const RowPredicate &predicate) noexcept;

} // namespace loglib::internal
