/**
 * @brief The program's two diagnostics loggers.
 *
 * Both write to the same log. The program logs its own events through app and passes loglib to the loglib calls, so
 * the logger field tells the two apart. The program creates the pair once. A window or a session only binds its
 * identity to each. Both are null loggers when the log is off.
 */
#pragma once

#include <jspdlog/jspdlog.h>

namespace logapp
{

/**
 * @brief The program's two diagnostics loggers.
 */
struct DiagnosticsLoggers
{
    /** @brief The logger for the program's own lines, named app. */
    jspdlog::json_logger app;
    /** @brief The logger passed to loglib, named loglib. */
    jspdlog::json_logger loglib;
};

} // namespace logapp
