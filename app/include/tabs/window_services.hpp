/**
 * @brief What the program shares between all of its main windows.
 *
 * The program creates each of these objects once and passes them to every window. A window that opens another one
 * passes them on, so all windows show the same preferences, theme and recent sessions. A window passes the part that
 * sessions need on to them.
 */
#pragma once

#include "session/session_services.hpp"

namespace logapp
{

class RegexTemplateRegistry;
class RememberedState;
class ThemeControl;
class UserPrompts;

/** @brief The shared objects of the windows. None of them is owned, and all must outlive the windows. */
struct WindowServices
{
    /** @brief What the sessions of a window need. */
    SessionServices session;

    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    UserPrompts &prompts;
    RememberedState &remembered;
    /** @brief The theme of the sessions, for the preferences, which change themes. */
    ThemeControl &theme;
    /** @brief The templates of the sessions, for their editor, which changes them. */
    RegexTemplateRegistry &templates;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
};

} // namespace logapp
