/**
 * @brief Warnings that carry the prefix of the program.
 *
 * The code that restores sessions, keeps recent files and guards the single instance warns through LogWarning, so its
 * lines are easy to find in a console log.
 */
#pragma once

#include <QDebug>

namespace logapp
{

/** @brief The text that every such warning starts with. Support looks for it. */
constexpr const char *LOG_PREFIX = "[StructLog]";

/** @brief Starts a warning with the prefix. Stream the rest of the message into the result. */
inline QDebug LogWarning()
{
    return qWarning() << LOG_PREFIX;
}

} // namespace logapp
