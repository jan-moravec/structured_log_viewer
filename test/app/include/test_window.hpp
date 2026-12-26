/**
 * @brief The main window and the settings that tests use in place of those of the program.
 *
 * The program creates its settings and other shared objects in main and passes them to the windows. This header does
 * the same for a test, so that a test needs one line for a window or a session.
 */
#pragma once

#include "settings/app_settings.hpp"
#include "window/main_window.hpp"

class RegexTemplateRegistry;
class SessionHistoryManager;
class ThemeControl;

namespace apptest_support
{

/**
 * @brief Keeps the settings and files of this executable apart from those of the user and of other test executables.
 *
 * Also clears what an earlier run saved. Call it before the first window or theme is created.
 */
void UseTestProfile();

/**
 * @brief The preferences of the test program. All of its windows, sessions and themes share them, as in the program.
 *
 * They are saved like those of the program, so call UseTestProfile first.
 */
[[nodiscard]] AppSettings &TestSettings();

/** @brief A main window with the preferences of the test program. */
class TestWindow : public MainWindow
{
public:
    explicit TestWindow(
        ThemeControl *theme = nullptr,
        SessionHistoryManager *history = nullptr,
        RegexTemplateRegistry *templates = nullptr,
        ChromeRestore chromeRestore = ChromeRestore::FromSettings
    );
};

} // namespace apptest_support
