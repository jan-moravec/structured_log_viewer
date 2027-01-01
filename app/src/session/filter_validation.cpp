#include "session/filter_validation.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/table/log_table.hpp>

#include <QCoreApplication>

#include <cstddef>
#include <ranges>
#include <utility>
#include <variant>
#include <vector>

namespace logapp
{

namespace
{

QString Text(const char *text)
{
    return QCoreApplication::translate("FilterValidation", text);
}

} // namespace

QString FilterValidationReasonString(FilterValidationReason reason)
{
    switch (reason)
    {
    case FilterValidationReason::OutOfRangeRow:
        return Text("column keys did not resolve to any column");
    case FilterValidationReason::EmptyEnumSelection:
        return Text("enumeration selection was empty (would hide every row)");
    case FilterValidationReason::TypeMismatch:
        return Text("filter type does not match column type");
    case FilterValidationReason::MissingTimeRange:
        return Text("time range is missing");
    case FilterValidationReason::MissingNumericRange:
        return Text("numeric range is missing");
    case FilterValidationReason::MissingBooleanSelection:
        return Text("no boolean side selected");
    }
    return Text("unknown");
}

QString DescribeDroppedFilters(const std::vector<FilterValidationFailure> &dropped)
{
    constexpr std::size_t MAX_SHOWN = 20;
    QString message = QCoreApplication::translate(
        "FilterValidation",
        "%n saved filters were dropped because they no longer fit the column layout:\n\n",
        nullptr,
        static_cast<int>(dropped.size())
    );
    for (const FilterValidationFailure &failure : dropped | std::views::take(MAX_SHOWN))
    {
        // The header of a column can be empty, so it does not tell whether there is a column.
        const QString header = failure.reason == FilterValidationReason::OutOfRangeRow
                                   ? Text("(out-of-range column)")
                                   : QString::fromStdString(failure.columnHeader);
        message += Text("- column '%1' (row %2): %3\n")
                       .arg(header)
                       .arg(failure.row)
                       .arg(FilterValidationReasonString(failure.reason));
    }
    if (dropped.size() > MAX_SHOWN)
    {
        message += Text("\u2026 and %1 more.").arg(dropped.size() - MAX_SHOWN);
    }
    return message;
}

std::optional<FilterValidationFailure> ValidateFilterAgainstColumns(
    const loglib::FilterCondition &filter, const loglib::LogTable &table
)
{
    const std::vector<loglib::Column> &columns = table.Layout().Columns();
    using loglib::ColumnType;

    const std::optional<size_t> resolvedColumn = loglib::FindColumnByKeys(filter.columnKeys, columns);
    if (!resolvedColumn.has_value())
    {
        return FilterValidationFailure{
            .reason = FilterValidationReason::OutOfRangeRow,
            .row = -1,
            .columnHeader = std::string{},
        };
    }
    const int resolvedRow = static_cast<int>(*resolvedColumn);

    const auto &column = columns[static_cast<size_t>(resolvedRow)];

    const auto *selection = std::get_if<loglib::EnumerationCondition>(&filter.test);
    if (selection != nullptr && selection->values.empty())
    {
        return FilterValidationFailure{
            .reason = FilterValidationReason::EmptyEnumSelection,
            .row = resolvedRow,
            .columnHeader = column.header,
        };
    }

    const bool isNumericColumn =
        column.type == ColumnType::Integer || column.type == ColumnType::Floating || column.type == ColumnType::Number;
    const bool isEnumLikeColumn = column.type == ColumnType::Enumeration || column.type == ColumnType::Level;
    // A saved configuration holds the type of a column only when the user chose it. A column still waiting for the
    // detector has no type yet, so a filter that needs one is kept, and it takes effect when the type is known.
    const bool awaitsDetection = table.IsAwaitingDetection(*resolvedColumn);
    const bool isTime = std::holds_alternative<loglib::TimeCondition>(filter.test);
    const bool typesMatch =
        (awaitsDetection && !isTime) || (isTime && column.type == ColumnType::Time) ||
        (selection != nullptr && isEnumLikeColumn) ||
        (std::holds_alternative<loglib::BooleanCondition>(filter.test) && column.type == ColumnType::Boolean) ||
        (std::holds_alternative<loglib::NumberCondition>(filter.test) && isNumericColumn) ||
        (std::holds_alternative<loglib::TextCondition>(filter.test) && column.type != ColumnType::Time &&
         !isEnumLikeColumn && column.type != ColumnType::Boolean && !isNumericColumn);
    if (!typesMatch)
    {
        return FilterValidationFailure{
            .reason = FilterValidationReason::TypeMismatch,
            .row = resolvedRow,
            .columnHeader = column.header,
        };
    }

    // An empty enumeration selection is already handled above.
    std::optional<FilterValidationReason> missing;
    if (const auto *time = std::get_if<loglib::TimeCondition>(&filter.test))
    {
        // At least one bound must be set; the other side is then open.
        if (!time->begin.has_value() && !time->end.has_value())
        {
            missing = FilterValidationReason::MissingTimeRange;
        }
    }
    else if (const auto *number = std::get_if<loglib::NumberCondition>(&filter.test))
    {
        if (!number->min.has_value() && !number->max.has_value())
        {
            missing = FilterValidationReason::MissingNumericRange;
        }
    }
    else if (
        const auto *boolean = std::get_if<loglib::BooleanCondition>(&filter.test);
        boolean != nullptr && !boolean->includeTrue && !boolean->includeFalse
    )
    {
        missing = FilterValidationReason::MissingBooleanSelection;
    }
    if (missing.has_value())
    {
        return FilterValidationFailure{.reason = *missing, .row = resolvedRow, .columnHeader = column.header};
    }

    return std::nullopt;
}

} // namespace logapp
