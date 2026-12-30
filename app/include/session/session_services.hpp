/**
 * @brief What the program shares with its sessions.
 *
 * A session and everything that shows it needs the preferences, the theme, the history and the regular expression
 * templates. The program creates each of them once. The struct holds no prompts, so the session layer cannot ask
 * questions or open dialogs.
 */
#pragma once

#include "support/diagnostics_loggers.hpp"

#include <loglib/time/time_zone_context.hpp>

class AppSettings;
class RegexTemplateRegistry;
class SessionHistoryManager;
class ThemeControl;

/** @brief The shared objects of the sessions. None of them is owned, and all must outlive the sessions. */
struct SessionServices
{
    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    /** @brief The preferences, which the sessions follow. */
    AppSettings &settings;
    /** @brief Gives the rows their colors, fonts and icons. */
    const ThemeControl &theme;
    /** @brief Saves the sessions. */
    SessionHistoryManager &history;
    /** @brief The templates that lines of text can be parsed with. */
    const RegexTemplateRegistry &templates;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)

    /** @brief The zone in which the sessions show times. */
    loglib::TimeZoneContext timeZone = {};

    /** @brief A window logs its own events with app, and its sessions add their identity to both. */
    DiagnosticsLoggers loggers = {};
};
