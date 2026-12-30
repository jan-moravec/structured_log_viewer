/**
 * @brief What the program shares between all of its main windows.
 *
 * The program creates each of these objects once and passes them to every window. A window that opens another one
 * passes them on, so all windows show the same preferences, theme and recent sessions.
 */
#pragma once

#include "support/diagnostics_loggers.hpp"

#include <loglib/time/time_zone_context.hpp>

class AppSettings;
class RegexTemplateRegistry;
class SessionHistoryManager;
class ThemeControl;
class RememberedState;
class UserPrompts;

/** @brief The shared objects. None of them is owned, and all must outlive the windows. */
struct WindowServices
{
    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    AppSettings &settings;
    UserPrompts &prompts;
    RememberedState &remembered;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)

    /** @brief Without it, the windows use the colors of the system. */
    ThemeControl *theme = nullptr;

    /** @brief Without it, no session is saved on its own and there are no recent sessions. */
    SessionHistoryManager *history = nullptr;

    /** @brief Without it, only the built-in regular expression templates exist and nobody can edit them. */
    RegexTemplateRegistry *templates = nullptr;

    /** @brief The zone in which the sessions show times. */
    loglib::TimeZoneContext timeZone = {};

    /** @brief A window logs its own events with app, and its sessions add their identity to both. */
    DiagnosticsLoggers loggers = {};
};
