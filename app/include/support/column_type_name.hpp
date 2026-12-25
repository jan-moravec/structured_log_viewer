/**
 * @brief The name of a column type as the user sees it.
 *
 * The column editor, the columns manager, the diagnostics and the header tooltips all show types, so they share this.
 */
#pragma once

#include <loglib/config/column.hpp>

#include <QString>

namespace logapp
{

/** @brief Returns the English name of a type, such as Floating-point. */
[[nodiscard]] inline QString ColumnTypeName(loglib::ColumnType type)
{
    using Type = loglib::ColumnType;
    switch (type)
    {
    case Type::Any:
        return QStringLiteral("Any");
    case Type::String:
        return QStringLiteral("String");
    case Type::Boolean:
        return QStringLiteral("Boolean");
    case Type::Integer:
        return QStringLiteral("Integer");
    case Type::Floating:
        return QStringLiteral("Floating-point");
    case Type::Number:
        return QStringLiteral("Number");
    case Type::Time:
        return QStringLiteral("Time");
    case Type::Enumeration:
        return QStringLiteral("Enumeration");
    case Type::Level:
        return QStringLiteral("Level");
    }
    return {};
}

} // namespace logapp
