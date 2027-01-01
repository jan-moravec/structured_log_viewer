#include "session/cell_filter.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/table/log_table.hpp>

#include <cmath>
#include <cstdint>
#include <string>
#include <variant>

namespace logapp
{

namespace
{

/** Returns a number as the filters compare it, or nothing for a value that is no number. */
std::optional<double> AsNumber(const loglib::LogValue &value)
{
    if (const auto *const integer = std::get_if<std::int64_t>(&value); integer != nullptr)
    {
        return static_cast<double>(*integer);
    }
    if (const auto *const large = std::get_if<std::uint64_t>(&value); large != nullptr)
    {
        return static_cast<double>(*large);
    }
    if (const auto *const number = std::get_if<double>(&value); number != nullptr && std::isfinite(*number))
    {
        return *number;
    }
    return std::nullopt;
}

} // namespace

std::optional<loglib::FilterCondition> ConditionForCell(
    const loglib::LogTable &table, std::size_t row, std::size_t column
)
{
    using loglib::ColumnType;
    const loglib::Column &target = table.Layout().Columns().at(column);
    loglib::FilterCondition condition{.columnKeys = target.keys, .test = {}};
    const loglib::LogValue value = table.ValueAt(row, column);
    switch (target.type)
    {
    case ColumnType::Time:
        return std::nullopt;
    case ColumnType::Boolean:
        if (const bool *const flag = std::get_if<bool>(&value); flag != nullptr)
        {
            condition.test = loglib::BooleanCondition{.includeTrue = *flag, .includeFalse = !*flag};
            return condition;
        }
        return std::nullopt;
    case ColumnType::Integer:
    case ColumnType::Floating:
    case ColumnType::Number:
        if (const std::optional<double> number = AsNumber(value); number.has_value())
        {
            condition.test = loglib::NumberCondition{.min = number, .max = number};
            return condition;
        }
        return std::nullopt;
    case ColumnType::Enumeration:
    case ColumnType::Level:
        if (const auto text = loglib::AsStringView(value); text.has_value() && !text->empty())
        {
            condition.test = loglib::EnumerationCondition{
                .values = {std::string(*text)},
                .exactValues = target.type == ColumnType::Enumeration && loglib::MayHoldLevels(target),
            };
            return condition;
        }
        return std::nullopt;
    case ColumnType::Any:
    case ColumnType::String:
        break;
    }
    std::string buffer;
    const std::string_view text = table.TextAt(row, column, buffer);
    if (text.empty())
    {
        return std::nullopt;
    }
    condition.test = loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = std::string(text)};
    return condition;
}

} // namespace logapp
