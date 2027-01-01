#include "session/filter_title.hpp"

#include "session/session_filter.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/query/query_format.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QCoreApplication>
#include <QStringList>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace logapp
{

namespace
{

QString Unset()
{
    return QCoreApplication::translate("FilterTitle", "(unset)");
}

QString TimeText(std::optional<int64_t> micros, const loglib::TimeZoneContext &timeZone)
{
    if (!micros.has_value())
    {
        return QStringLiteral("any");
    }
    const loglib::TimeStamp time{std::chrono::microseconds{*micros}};
    return QString::fromStdString(timeZone.Format(time, loglib::DEFAULT_TIME_PRINT_FORMAT));
}

QString ValuesText(const loglib::EnumerationCondition &condition)
{
    QStringList values;
    values.reserve(static_cast<qsizetype>(condition.values.size()));
    for (const std::string &value : condition.values)
    {
        values.append(QString::fromStdString(value));
    }
    return values.isEmpty() ? Unset() : values.join(QStringLiteral(", "));
}

/** A round bracket marks a limit that does not match itself, as in math. */
QString NumbersText(const loglib::NumberCondition &condition)
{
    const loglib::NumberBound min =
        condition.min.has_value() ? loglib::DescribeMinimum(*condition.min) : loglib::NumberBound{.text = "-inf"};
    const loglib::NumberBound max =
        condition.max.has_value() ? loglib::DescribeMaximum(*condition.max) : loglib::NumberBound{.text = "+inf"};
    return QStringLiteral("%1%2, %3%4")
        .arg(
            min.exclusive ? QStringLiteral("(") : QStringLiteral("["),
            QString::fromStdString(min.text),
            QString::fromStdString(max.text),
            max.exclusive ? QStringLiteral(")") : QStringLiteral("]")
        );
}

QString BooleanText(const loglib::BooleanCondition &condition)
{
    if (condition.includeTrue && condition.includeFalse)
    {
        return QStringLiteral("true, false");
    }
    if (condition.includeTrue)
    {
        return QStringLiteral("true");
    }
    return condition.includeFalse ? QStringLiteral("false") : Unset();
}

QString PatternText(const loglib::TextCondition &condition)
{
    if (!condition.pattern.empty())
    {
        return QString::fromStdString(condition.pattern);
    }
    // This one finds empty values. The other kinds find nothing in particular without a pattern.
    return condition.match == loglib::TextMatch::Exactly ? QStringLiteral("\"\"") : Unset();
}

} // namespace

QString FilterTitle(const loglib::FilterCondition &condition, const loglib::TimeZoneContext &timeZone)
{
    if (const auto *time = std::get_if<loglib::TimeCondition>(&condition.test))
    {
        return TimeText(time->begin, timeZone) + QStringLiteral(" - ") + TimeText(time->end, timeZone);
    }
    if (const auto *values = std::get_if<loglib::EnumerationCondition>(&condition.test))
    {
        return ValuesText(*values);
    }
    if (const auto *numbers = std::get_if<loglib::NumberCondition>(&condition.test))
    {
        return NumbersText(*numbers);
    }
    if (const auto *boolean = std::get_if<loglib::BooleanCondition>(&condition.test))
    {
        return BooleanText(*boolean);
    }
    const auto *text = std::get_if<loglib::TextCondition>(&condition.test);
    return text == nullptr ? Unset() : PatternText(*text);
}

QString FilterTitle(const SessionFilter &filter, const loglib::TimeZoneContext &timeZone)
{
    const QString title = FilterTitle(filter.condition, timeZone);
    return filter.hidesMatches ? QCoreApplication::translate("FilterTitle", "not %1").arg(title) : title;
}

} // namespace logapp
