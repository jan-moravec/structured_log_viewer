/**
 * @brief Filters for the tests, by the index of a column.
 *
 * A filter names its column by the keys of the log, but a test knows the index of the column. The functions here look
 * up the keys, so a test can set a filter as the filter editor does, or give one to the editor.
 */
#pragma once

#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>

#include <QString>
#include <QStringList>

#include <cstddef>
#include <string>
#include <utility>
#include <variant>

using namespace logapp;

namespace apptest_support
{

/** @brief What a filter does with a value. */
using FilterTest = decltype(loglib::FilterCondition::test);

/** @brief Returns a filter for a column. */
[[nodiscard]] inline loglib::FilterCondition FilterOn(const LogModel &model, int column, FilterTest test)
{
    return {.columnKeys = model.Layout().Columns().at(static_cast<std::size_t>(column)).keys, .test = std::move(test)};
}

/** @brief Returns the test that lets the given values through. */
[[nodiscard]] inline loglib::EnumerationCondition Values(const QStringList &values)
{
    loglib::EnumerationCondition condition;
    for (const QString &value : values)
    {
        condition.values.push_back(value.toStdString());
    }
    return condition;
}

/** @brief Sets a filter as the filter editor does, which takes the values of an enumeration as they are spelled. */
inline void SetFilter(LogSession *session, const QString &id, int column, FilterTest test)
{
    const loglib::Column &target = session->Model()->Layout().Columns().at(static_cast<std::size_t>(column));
    if (auto *values = std::get_if<loglib::EnumerationCondition>(&test))
    {
        values->exactValues = target.type == loglib::ColumnType::Enumeration && loglib::MayHoldLevels(target);
    }
    session->Filters().Set(id.toStdString(), {.condition = FilterOn(*session->Model(), column, std::move(test))});
}

} // namespace apptest_support
