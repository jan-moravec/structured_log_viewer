/**
 * @brief Fits the columns of a configuration to a log that is already open.
 *
 * A configuration names the columns that its author wanted to see. A log that is open has columns for the keys of its
 * rows. MergeColumns combines the two, so that loading a configuration never empties the table or removes a column.
 * SessionLoader calls it before it hands the columns to the session.
 */
#pragma once

#include <loglib/config/column.hpp>

#include <vector>

namespace loglib
{
class KeyIndex;
}

namespace logapp
{

/**
 * @brief Returns the columns for a table that shows a log and gets a configuration.
 *
 * First come the columns of the configuration that the log has, then the other columns of the log, then the columns of
 * the configuration that the log does not have. A column that the configuration does not name stays as it is, because
 * the rows in the table are not read again. A column of the configuration counts as part of the log if the rows have
 * one of its keys.
 *
 * @param configuration The columns of the configuration, in its order.
 * @param shown The columns of the table now.
 * @param logKeys The keys of the rows.
 */
[[nodiscard]] std::vector<loglib::Column> MergeColumns(
    std::vector<loglib::Column> configuration, const std::vector<loglib::Column> &shown, const loglib::KeyIndex &logKeys
);

} // namespace logapp
