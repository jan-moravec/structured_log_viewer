/**
 * @brief Decides on which side of a column its values are.
 *
 * Numbers of different length are easy to compare when their last digits are below each other. RowAppearance uses this
 * for the cells and HeaderAppearance for the header above them.
 */
#pragma once

#include <loglib/table/log_table.hpp>

#include <QVariant>

namespace logapp
{

/**
 * @brief Returns the value of a column for Qt::TextAlignmentRole. It is invalid for everything but numbers.
 *
 * A column is a number column only when its type is known, so the text does not jump while the type is still detected.
 */
[[nodiscard]] QVariant ColumnAlignment(const loglib::LogTable &table, int column);

} // namespace logapp
