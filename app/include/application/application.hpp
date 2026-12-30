/**
 * @brief The running program: what its windows share, and how they come and go.
 *
 * Application creates every main window. It opens what the program was started with, brings the windows of the last run
 * back, chooses a window for files that arrive later, and saves everything when the program quits.
 *
 * The main function reads the command line and passes the result to it. WindowRegistry keeps the open windows for it.
 */
#pragma once

#include "application/data_folders.hpp"
#include "application/window_registry.hpp"
#include "session/session_history_manager.hpp"
#include "session/workspace_persistence.hpp"
#include "settings/app_settings.hpp"
#include "settings/regex_template_registry.hpp"
#include "settings/remembered_state.hpp"
#include "support/diagnostics_loggers.hpp"
#include "theme/application_appearance.hpp"
#include "theme/system_color_scheme.hpp"
#include "theme/theme_control.hpp"
#include "window/main_window.hpp"

#include <loglib/time/time_zone_context.hpp>

#include <QObject>
#include <QSettings>
#include <QStringList>

#include <memory>

class UserPrompts;

namespace logapp
{
struct ParsedCli;
} // namespace logapp

/** @brief Owns the shared objects and the windows. */
class Application : public QObject
{
    Q_OBJECT

public:
    /** @brief What differs between the program and a test. */
    struct Environment
    {
        std::unique_ptr<UserPrompts> prompts;
        /** @brief Where the preferences, the remembered state and the list of recent sessions are saved. */
        std::unique_ptr<QSettings> settings;
        DataFolders folders;
        /** @brief Tells whether the desktop is light or dark. */
        std::unique_ptr<SystemColorScheme> colorScheme = SystemColorScheme::OfDesktop();
        /** @brief The zone in which the windows show times. */
        loglib::TimeZoneContext timeZone = {};
        DiagnosticsLoggers loggers = {};
        /** @brief False for an instance that runs beside the first one. It does not touch the saved windows. */
        bool isPrimary = true;
    };

    /** @brief Files to open while the program runs. */
    struct OpenRequest
    {
        /** @brief Without any files, the user wants a new window. */
        QStringList files;
        /** @brief How many further files were left out, because there were too many. */
        int droppedCount = 0;
        bool disableRotationHistory = false;
    };

    explicit Application(Environment environment);
    ~Application() override;

    Application(const Application &) = delete;
    Application &operator=(const Application &) = delete;
    Application(Application &&) = delete;
    Application &operator=(Application &&) = delete;

    /**
     * @brief Shows the first window, and opens what the command line names.
     *
     * If it names nothing, the windows of the last run come back, unless the user turned that off.
     */
    void Start(const logapp::ParsedCli &commandLine);

    /**
     * @brief Opens files from another launch or from the operating system.
     *
     * They go to the active window, or else to any other, in a tab that is empty. Without a window, or without files, a
     * new window opens.
     */
    void OpenFiles(const OpenRequest &request);

    /**
     * @brief Saves all windows for the next start and closes them.
     *
     * Happens on its own when the program quits. A second call does nothing.
     */
    void SaveAndCloseWindows();

    [[nodiscard]] const WindowRegistry &Windows() const noexcept
    {
        return mWindows;
    }

    [[nodiscard]] AppSettings &Settings() noexcept
    {
        return mSettings;
    }

    [[nodiscard]] SessionHistoryManager &History() noexcept
    {
        return mHistory;
    }

private:
    [[nodiscard]] MainWindow *CreateWindow(MainWindow::ChromeRestore chromeRestore);

    /** @brief Creates a window and brings it to the front. */
    MainWindow *ShowNewWindow();

    /** @brief Brings the saved windows back, the first one in the given window. Returns whether there were any. */
    bool RestoreWorkspace(MainWindow &first);

    /**
     * @brief Brings the sessions back that were open last, each in a window of its own.
     *
     * This is for a start without saved windows, for example after a first run that crashed. If a workspace was saved
     * before, it comes back instead. If no session was open, the last one comes back.
     */
    void RestoreOpenSessions(MainWindow &first);

    // The windows use everything else, so they are destroyed first.
    std::unique_ptr<QSettings> mStore;
    AppSettings mSettings;
    RememberedState mRemembered;
    std::unique_ptr<UserPrompts> mPrompts;
    ThemeControl mTheme;
    /** @brief Created before any window, so that it applies a theme before the widgets hear about it. */
    ApplicationAppearance mAppearance;
    RegexTemplateRegistry mTemplates;
    SessionHistoryManager mHistory;
    logapp::persistence::WorkspacePersistence mWorkspace;
    loglib::TimeZoneContext mTimeZone;
    DiagnosticsLoggers mLoggers;
    bool mIsPrimary;
    bool mHasQuit = false;
    /** @brief Saved windows beyond the limit for one start. They are saved again when the program quits. */
    logapp::persistence::Workspace mDeferredWindows;
    WindowRegistry mWindows;
};
