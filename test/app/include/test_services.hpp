/**
 * @brief The shared objects of the program, made new for each test.
 *
 * The program creates its settings, theme, history and templates once and passes them to its windows. A test gets a set
 * of its own here, on files in a temporary folder, so that no test sees what another one saved. TestTab, TestWindow and
 * TestSessionTabs use it.
 */
#pragma once

#include "application/data_folders.hpp"
#include "session/session_history_manager.hpp"
#include "settings/app_settings.hpp"
#include "settings/regex_template_registry.hpp"
#include "settings/remembered_state.hpp"
#include "test_color_scheme.hpp"
#include "test_recent_sessions.hpp"
#include "theme/theme_control.hpp"
#include "window/window_services.hpp"

#include <QSettings>
#include <QTemporaryDir>

namespace apptest_support
{

/** @brief One set of shared objects. The theme reads the settings, so the two belong together. */
class TestServices
{
public:
    TestServices();
    ~TestServices() = default;

    TestServices(const TestServices &) = delete;
    TestServices &operator=(const TestServices &) = delete;
    TestServices(TestServices &&) = delete;
    TestServices &operator=(TestServices &&) = delete;

private:
    QTemporaryDir mFolder;

public:
    DataFolders folders;
    QSettings store;
    AppSettings settings{store};
    RememberedState remembered{store};
    /** @brief The desktop that the theme sees. It is light until a test changes it. */
    DesktopState desktop;
    ThemeControl theme;
    SessionHistoryManager history;
    RegexTemplateRegistry templates;

    /** @brief What a session needs. A test that reads a history of its own passes it here. */
    [[nodiscard]] SessionServices Session(SessionHistoryManager *otherHistory = nullptr);

    /** @brief What a window needs. Each object that is not given is the one of this set. */
    [[nodiscard]] WindowServices Window(
        ThemeControl *otherTheme = nullptr,
        SessionHistoryManager *otherHistory = nullptr,
        RegexTemplateRegistry *otherTemplates = nullptr
    );
};

/** @brief The shared objects of the running test. Call UseTestProfile first. */
[[nodiscard]] TestServices &Services();

/**
 * @brief Drops the shared objects, so that the next use makes new ones.
 *
 * Call it before each test, when nothing that uses them is left.
 */
void ResetServices();

} // namespace apptest_support
