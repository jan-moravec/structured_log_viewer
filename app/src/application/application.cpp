#include "application/application.hpp"

#include "application/cli_parser.hpp"
#include "session/log_session.hpp"
#include "support/log_warning.hpp"
#include "support/user_prompts.hpp"
#include "window/session_archive.hpp"
#include "window/session_opener.hpp"
#include "window/window_services.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QFileInfo>
#include <QStatusBar>
#include <QString>
#include <QtGlobal>

#include <cstddef>
#include <exception>
#include <utility>
#include <vector>

using logapp::persistence::Workspace;
using logapp::persistence::WorkspacePersistence;
using logapp::persistence::WorkspaceWindow;

namespace
{

/** Longer than for other messages, because these appear together with a new window. */
constexpr int STATUS_TIMEOUT_MS = 8000;

/** Keeps a start with an unusual number of windows from taking very long. */
constexpr std::size_t MAX_RESTORED_WINDOWS = WorkspacePersistence::DEFAULT_RESTORE_CAP;

} // namespace

Application::Application(Environment environment)
    : mStore(std::move(environment.settings)),
      mSettings(*mStore),
      mRemembered(*mStore),
      mPrompts(std::move(environment.prompts)),
      mTheme(mSettings, environment.folders.themes, QApplication::font(), std::move(environment.colorScheme)),
      mAppearance(mTheme),
      mTemplates(environment.folders.regexTemplates),
      mHistory(mSettings, environment.folders.sessions, std::make_unique<QSettingsRecentsIndexStorage>(*mStore)),
      mWorkspace(environment.folders.sessions),
      mTimeZone(std::move(environment.timeZone)),
      mLoggers(std::move(environment.loggers)),
      mIsPrimary(environment.isPrimary)
{
    mHistory.SetPublishingEnabled(mIsPrimary);
    // The operating system can also end the program, without closing the windows first.
    connect(qApp, &QCoreApplication::aboutToQuit, this, &Application::SaveAndCloseWindows);
}

Application::~Application() = default;

void Application::Start(const logapp::ParsedCli &commandLine)
{
    const SessionHistoryManager::CleanupReport cleanup = mHistory.CleanupOrphanFiles();

    MainWindow &first = *CreateWindow(MainWindow::ChromeRestore::Deferred);
    first.activeSession()->SetDisableRotationHistoryOverride(commandLine.disableRotationHistory);
    if (!commandLine.files.isEmpty())
    {
        first.Opener()->OpenFromOutside(commandLine.files);
    }
    // Standard input can be read only now, so it replaces the files.
    if (commandLine.readStdin)
    {
        first.Opener()->OpenStandardInput();
    }

    const bool opensNothing = commandLine.files.isEmpty() && !commandLine.readStdin;
    const bool restores = opensNothing && mIsPrimary && mSettings.RestoreLastSession();
    if (!restores || !RestoreWorkspace(first))
    {
        first.RestoreWindowChrome();
        if (restores)
        {
            RestoreOpenSessions(first);
        }
    }
    first.show();

    if (cleanup.capped)
    {
        first.statusBar()->showMessage(
            tr("Cleaned up %1 orphan session files; more will be removed on the next launch.")
                .arg(cleanup.deletedCount),
            STATUS_TIMEOUT_MS
        );
    }
}

bool Application::RestoreWorkspace(MainWindow &first)
{
    WorkspacePersistence::RestorePlan plan = WorkspacePersistence::PlanRestore(mWorkspace.Read(), MAX_RESTORED_WINDOWS);
    mDeferredWindows = std::move(plan.deferred);
    if (!mDeferredWindows.windows.empty())
    {
        logapp::LogWarning() << "Restoring" << plan.toRestore.windows.size() << "windows. Another"
                             << mDeferredWindows.windows.size() << "stay saved for a later start.";
    }

    const QString snapshotFolder = mWorkspace.GenerationDirPath(plan.toRestore.generation);
    MainWindow *window = &first;
    for (const WorkspaceWindow &saved : plan.toRestore.windows)
    {
        if (window == nullptr)
        {
            window = CreateWindow(MainWindow::ChromeRestore::Deferred);
        }
        try
        {
            window->ApplyWorkspaceWindow(saved, snapshotFolder);
        }
        catch (const std::exception &error)
        {
            // Without this, the program could not start again until the user deletes the saved windows.
            mPrompts->Show(
                window,
                UserPrompts::Severity::Warning,
                tr("Could Not Restore Session"),
                tr("The previous window could not be restored:\n%1").arg(QString::fromUtf8(error.what()))
            );
        }
        if (saved.geometry.isEmpty() && saved.dockState.isEmpty())
        {
            window->RestoreWindowChrome();
        }
        // The first window is shown last, so that it is in front.
        if (window != &first)
        {
            window->show();
        }
        window = nullptr;
    }
    return !plan.toRestore.windows.empty();
}

void Application::RestoreOpenSessions(MainWindow &first)
{
    QStringList files;
    // Taking the marks first keeps a session that ends the program from being restored again at every start.
    for (const QString &uuid : mHistory.TakeOpenSessions())
    {
        const QString file = mHistory.PathForUuid(uuid);
        if (!QFileInfo::exists(file))
        {
            mHistory.Remove(uuid);
        }
        else
        {
            files.append(file);
        }
    }
    if (std::cmp_greater(files.size(), MAX_RESTORED_WINDOWS))
    {
        logapp::LogWarning() << "Restoring only" << MAX_RESTORED_WINDOWS << "of" << files.size()
                             << "sessions. The others are still in the recent sessions.";
        files.resize(static_cast<qsizetype>(MAX_RESTORED_WINDOWS));
    }
    if (files.isEmpty())
    {
        files.append(mHistory.LastSessionPath().value_or(QString()));
    }

    first.Opener()->OpenLastSession(files.takeFirst());
    for (const QString &file : std::as_const(files))
    {
        MainWindow *const window = CreateWindow(MainWindow::ChromeRestore::FromSettings);
        window->Opener()->OpenLastSession(file);
        window->show();
    }
}

void Application::OpenFiles(const OpenRequest &request)
{
    MainWindow *window = request.files.isEmpty() ? nullptr : mWindows.WindowForFiles();
    if (window == nullptr)
    {
        window = ShowNewWindow();
    }
    else
    {
        window->raise();
        window->activateWindow();
    }
    // The files must not replace what the user is looking at.
    window->Opener()->SelectEmptyTab();
    // This belongs to the session, so set it after the tab is selected.
    window->activeSession()->SetDisableRotationHistoryOverride(request.disableRotationHistory);
    if (!request.files.isEmpty())
    {
        window->Opener()->OpenFromOutside(request.files);
    }
    if (request.droppedCount > 0)
    {
        window->statusBar()->showMessage(
            tr("Opened forwarded files; %n additional files were dropped (single-launch limit).",
               nullptr,
               request.droppedCount),
            STATUS_TIMEOUT_MS
        );
    }
}

void Application::SaveAndCloseWindows()
{
    if (std::exchange(mHasQuit, true))
    {
        return;
    }
    const std::vector<MainWindow *> openWindows = mWindows.OpenWindows();
    QStringList openSessions;
    for (const MainWindow *const window : openWindows)
    {
        window->Archive()->SaveForRestart();
        openSessions.append(window->activeSession()->RestorableSessionUuid());
    }
    Workspace workspace;
    workspace.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
    workspace.windows = mWindows.WindowsToRestore();
    for (const WorkspaceWindow &window : workspace.windows)
    {
        // The order of the windows stands in for the order in which they were used, which is not tracked.
        workspace.mruOrder.append(window.windowUuid);
    }

    // Closing a window removes its sessions from those that are open, so add them after that.
    for (MainWindow *const window : openWindows)
    {
        window->close();
    }
    mHistory.AddOpenSessions(openSessions);
    if (mIsPrimary)
    {
        (void)mWorkspace.Publish(
            WorkspacePersistence::MergeCapturedWithDeferred(std::move(workspace), mDeferredWindows)
        );
    }
}

MainWindow *Application::CreateWindow(MainWindow::ChromeRestore chromeRestore)
{
    auto *const window = new MainWindow(
        {
            .session =
                {
                    .settings = mSettings,
                    .theme = mTheme,
                    .history = mHistory,
                    .templates = mTemplates,
                    .timeZone = mTimeZone,
                    .loggers = mLoggers,
                },
            .prompts = *mPrompts,
            .remembered = mRemembered,
            .theme = mTheme,
            .templates = mTemplates,
        },
        chromeRestore
    );
    mWindows.Add(window);
    connect(window, &MainWindow::newWindowRequested, this, &Application::ShowNewWindow);
    return window;
}

MainWindow *Application::ShowNewWindow()
{
    MainWindow *const window = CreateWindow(MainWindow::ChromeRestore::FromSettings);
    window->show();
    window->raise();
    window->activateWindow();
    return window;
}
