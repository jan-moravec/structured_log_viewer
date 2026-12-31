/**
 * @brief The running program: what its windows share, and how they come and go.
 *
 * Application creates every main window. It opens what the program was started with, brings the windows of the last run
 * back, chooses a window for files that arrive later, and saves sessions and windows while the program runs and when it
 * quits.
 *
 * The main function reads the command line and passes the result to it. WindowRegistry keeps the open windows for it.
 */
#pragma once

#include "application/data_folders.hpp"
#include "application/window_registry.hpp"
#include "session/saved_window.hpp"
#include "session/session_store.hpp"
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
#include <QPointer>
#include <QSettings>
#include <QStringList>
#include <QTimer>

#include <chrono>
#include <memory>
#include <vector>

class LogSession;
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
        /** @brief Where the preferences and the remembered state are saved. */
        std::unique_ptr<QSettings> settings;
        DataFolders folders;
        /** @brief Tells whether the desktop is light or dark. */
        std::unique_ptr<SystemColorScheme> colorScheme = SystemColorScheme::OfDesktop();
        /** @brief The zone in which the windows show times. */
        loglib::TimeZoneContext timeZone;
        DiagnosticsLoggers loggers = {};
        /**
         * @brief False for an instance that runs beside the first one. It saves its sessions, but does not touch the
         * saved windows.
         */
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

    [[nodiscard]] SessionStore &Sessions() noexcept
    {
        return mSessions;
    }

    /** @brief How long after a change everything is saved. A crash loses at most this much. */
    static constexpr std::chrono::milliseconds SAVE_DELAY{2000};

private:
    [[nodiscard]] MainWindow *CreateWindow(MainWindow::ChromeRestore chromeRestore);

    /** @brief Creates a window and brings it to the front. */
    MainWindow *ShowNewWindow();

    /**
     * @brief Reads the saved windows, or moves their sessions to Recent Sessions if they are not restored. Only the
     * first instance does this.
     */
    [[nodiscard]] SessionStore::Restore TakeSavedWindows(bool restores);

    /**
     * @brief Brings the saved windows back, the first one in the given window.
     *
     * @return For each window that was created or used, the tabs that could not be opened.
     */
    [[nodiscard]] std::vector<std::pair<MainWindow *, QStringList>> RestoreWindows(
        MainWindow &first, const std::vector<SavedWindow> &windows
    );

    /** @brief Records that the restore is done, once no restored tab loads any more. */
    void CheckRestore();

    /** @brief Starts the timer for the next save, if it does not run yet. */
    void ScheduleSave();

    /** @brief Saves what changed since the last save. */
    void SaveChanges();

    /**
     * @brief Writes the changed sessions and then the windows in one step.
     *
     * @return False if nothing was written. The sessions stay marked as not saved then.
     */
    bool Save(SessionStore::Listing listing, SessionStore::Patience patience, bool endsRestore);

    /** @brief The sessions of all open windows. */
    [[nodiscard]] std::vector<LogSession *> OpenSessions() const;

    /** @brief Tells the user that sessions cannot be saved, or that saved ones are not there. */
    void ReportStoreProblems(MainWindow &window, bool lastRestoreFailed);

    // The windows use everything else, so they are destroyed first.
    std::unique_ptr<QSettings> mStore;
    AppSettings mSettings;
    RememberedState mRemembered;
    std::unique_ptr<UserPrompts> mPrompts;
    ThemeControl mTheme;
    /** @brief Created before any window, so that it applies a theme before the widgets hear about it. */
    ApplicationAppearance mAppearance;
    RegexTemplateRegistry mTemplates;
    SessionStore mSessions;
    loglib::TimeZoneContext mTimeZone;
    DiagnosticsLoggers mLoggers;
    bool mIsPrimary;
    bool mHasQuit = false;
    QTimer mSaveTimer;
    /** @brief The saved windows are not taken over, or not all windows are there, so they must not be replaced yet. */
    bool mIsStarting = false;
    /** @brief Whether this instance writes the windows. */
    bool mSavesWindows = false;
    /** @brief The store still says that a restore runs. */
    bool mIsRestoreUnfinished = false;
    /** @brief The restored tabs that may still be loading. */
    std::vector<QPointer<LogSession>> mRestoring;
    WindowRegistry mWindows;
};
