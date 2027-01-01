/**
 * @brief Opens the log that the program writes about itself.
 *
 * The file is in the data folder of the user. The environment variable SLV_LOG_LEVEL sets how much is written. The main
 * function opens it once and passes the loggers to Application.
 */
#pragma once

#include "support/diagnostics_loggers.hpp"

namespace logapp
{

/**
 * @brief Opens the log file and returns the loggers that write to it.
 *
 * Only one program may do this at a time, because the file is replaced when it is full. If the file cannot be opened,
 * the loggers write nothing.
 */
[[nodiscard]] DiagnosticsLoggers OpenDiagnosticsLog();

} // namespace logapp
