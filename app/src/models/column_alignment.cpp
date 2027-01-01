#include "models/column_alignment.hpp"

#include <loglib/config/column.hpp>

#include <Qt>

#include <cstddef>

namespace logapp
{

QVariant ColumnAlignment(const loglib::LogTable &table, int column)
{
    switch (table.Layout().Columns()[static_cast<std::size_t>(column)].type)
    {
    case loglib::ColumnType::Integer:
    case loglib::ColumnType::Floating:
    case loglib::ColumnType::Number:
        return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
    default:
        return {};
    }
}

} // namespace logapp
