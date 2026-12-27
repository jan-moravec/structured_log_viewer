/**
 * @brief Names the columns of a log so that the user can tell them apart.
 *
 * Two columns can have the same header. The menus, the status bar and the filter titles of a window add the keys of the
 * log to such a header, and they all get the names from here, so that a column has the same name everywhere.
 */
#pragma once

#include <loglib/config/column.hpp>

#include <QString>

#include <cstddef>
#include <vector>

namespace logapp
{

/** @brief Returns a name for every column, in the order of the columns. */
[[nodiscard]] std::vector<QString> ColumnLabels(const std::vector<loglib::Column> &columns);

/** @brief Returns the name of one column, or an empty text if there is no such column. */
[[nodiscard]] QString ColumnLabel(const std::vector<loglib::Column> &columns, std::size_t index);

/**
 * @brief Returns what a menu of the visible columns says when there are none, or an empty text if there is one.
 *
 * An empty menu would leave the user to guess whether the log has no columns yet or all of them are hidden.
 */
[[nodiscard]] QString NoVisibleColumnNote(const std::vector<loglib::Column> &columns);

} // namespace logapp
