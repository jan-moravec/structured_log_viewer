#include "application/application.hpp"

#include "application/cli_parser.hpp"
#include "session/log_session.hpp"
#include "support/log_warning.hpp"
#include "support/user_prompts.hpp"
#include "tabs/session_archive.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "tabs/window_services.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QStatusBar>
#include <QString>
#include <QtGlobal>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace logapp
{

namespace
{

/** Longer than for other messages, because these appear together with a new window. */
constexpr int STATUS_TIMEOUT_MS = 8000;

/** How the files of a launch are opened. */
SessionLoader::RotatedHistory HistoryFor(bool disableRotationHistory)
{
    return disableRotationHistory ? SessionLoader::RotatedHistory::Off : SessionLoader::RotatedHistory::Add;
}

} // namespace

Application::Application(Environment environment)
    : mStore(std::move(environment.settings)),
      mSettings(*mStore),
      mRemembered(*mStore),
      mPrompts(std::move(environment.prompts)),
      mTheme(mSettings, environment.folders.themes, QApplication::font(), std::move(environment.colorScheme)),
      mAppearance(mTheme),
      mTemplates(environment.folders.regexTemplates),
      mSessions(mSettings, environment.folders.sessionDatabase),
      mTimeZone(std::move(environment.timeZone)),
      mLoggers(std::move(environment.loggers)),
      mIsPrimary(environment.isPrimary)
{
    mSaveTimer.setSingleShot(true);
    mSaveTimer.setInterval(SAVE_DELAY);
    connect(&mSaveTimer, &QTimer::timeout, this, &Application::SaveChanges);
    connect(&mWindows, &WindowRegistry::closedWindowDropped, this, &Application::ScheduleSave);
    // The operating system can also end the program, without closing the windows first.
    connect(qApp, &QCoreApplication::aboutToQuit, this, &Application::SaveAndCloseWindows);
}

Application::~Application() = default;

void Application::Start(const ParsedCli &commandLine)
{
    mIsStarting = true;
    MainWindow &first = *CreateWindow(MainWindow::ChromeRestore::Deferred);

    const bool opensNothing = commandLine.files.isEmpty() && !commandLine.readStdin;
    // Before anything opens, because opening can show a dialog, during which the timer runs.
    const SessionStore::Restore restore = TakeSavedWindows(opensNothing && mSettings.RestoreLastSession());
    std::vector<std::pair<MainWindow *, QStringList>> problems;
    if (restore.windows.empty())
    {
        if (!commandLine.files.isEmpty())
        {
            first.Opener()->OpenFromOutside(commandLine.files, HistoryFor(commandLine.disableRotationHistory));
        }
        // Standard input can be read only now, so it replaces the files.
        if (commandLine.readStdin)
        {
            first.Opener()->OpenStandardInput();
        }
        first.RestoreWindowChrome();
    }
    else
    {
        problems = RestoreWindows(first, restore.windows);
    }
    mIsStarting = false;
    // The first window is shown last, so that it is in front.
    first.show();

    for (const auto &[window, windowProblems] : problems)
    {
        window->ShowRestoreProblems(windowProblems);
    }
    ReportStoreProblems(first, restore.lastRestoreFailed);
    CheckRestore();
}

SessionStore::Restore Application::TakeSavedWindows(bool restores)
{
    if (!mIsPrimary)
    {
        return {};
    }
    // Windows that cannot be taken over are not replaced, so that a later start can.
    if (!restores)
    {
        mSavesWindows = mSessions.DropWindows();
        return {};
    }
    std::optional<SessionStore::Restore> restore = mSessions.StartRestore();
    if (!restore.has_value())
    {
        return {};
    }
    mSavesWindows = true;
    mIsRestoreUnfinished = !restore->windows.empty();
    return std::move(*restore);
}

std::vector<std::pair<MainWindow *, QStringList>> Application::RestoreWindows(
    MainWindow &first, const std::vector<SavedWindow> &windows
)
{
    std::vector<std::pair<MainWindow *, QStringList>> problems;
    for (const SavedWindow &saved : windows)
    {
        MainWindow *const window = problems.empty() ? &first : CreateWindow(MainWindow::ChromeRestore::Deferred);
        problems.emplace_back(window, window->RestoreWindow(saved));
        if (saved.geometry.isEmpty() && saved.dockState.isEmpty())
        {
            window->RestoreWindowChrome();
        }
        if (window != &first)
        {
            window->show();
        }
        for (LogSession *const session : window->Tabs()->Sessions())
        {
            if (session->IsRestoring())
            {
                mRestoring.emplace_back(session);
                connect(session, &LogSession::restoreSettled, this, &Application::CheckRestore);
                // A tab that is closed counts as done. Queued, so that the tab is gone when it is counted.
                connect(session, &QObject::destroyed, this, &Application::CheckRestore, Qt::QueuedConnection);
            }
        }
    }
    return problems;
}

void Application::CheckRestore()
{
    if (!mIsRestoreUnfinished || mIsStarting)
    {
        return;
    }
    std::erase_if(mRestoring, [](const QPointer<LogSession> &session) {
        return session.isNull() || !session->IsRestoring();
    });
    if (!mRestoring.empty())
    {
        return;
    }
    mIsRestoreUnfinished = !mSessions.FinishRestore();
    if (mIsRestoreUnfinished)
    {
        ScheduleSave();
    }
}

void Application::ReportStoreProblems(MainWindow &window, bool lastRestoreFailed)
{
    const auto show = [this, &window](const QString &title, const QString &message) {
        mPrompts->Show(&window, UserPrompts::Severity::Warning, title, message);
    };
    if (!mSessions.IsAvailable())
    {
        show(
            tr("Sessions Cannot Be Saved"),
            tr("Recent Sessions and your windows are not saved, because this file cannot be written:\n%1")
                .arg(QDir::toNativeSeparators(mSessions.DatabasePath()))
        );
    }
    if (!mSessions.DamagedDatabase().isEmpty())
    {
        show(
            tr("Saved Sessions Are Damaged"),
            tr("This file is damaged, so Recent Sessions and your windows start empty. The file is left as it is.\n%1")
                .arg(QDir::toNativeSeparators(mSessions.DamagedDatabase()))
        );
    }
    if (lastRestoreFailed)
    {
        show(
            tr("Windows Not Restored"),
            tr("The program ended while it restored your windows, so it started without them. Their sessions are in "
               "File \u25b8 Recent Sessions.")
        );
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
    if (!request.files.isEmpty())
    {
        window->Opener()->OpenFromOutside(request.files, HistoryFor(request.disableRotationHistory));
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

void Application::ScheduleSave()
{
    if (!mHasQuit && mSessions.IsAvailable() && !mSaveTimer.isActive())
    {
        mSaveTimer.start();
    }
}

void Application::SaveChanges()
{
    if (mIsStarting)
    {
        ScheduleSave();
        return;
    }
    CheckRestore();
    // A short wait, because the window must stay responsive and the next try is soon.
    if (!Save(SessionStore::Listing::Unchanged, SessionStore::Patience::Short, /*endsRestore=*/false))
    {
        ScheduleSave();
    }
}

bool Application::Save(SessionStore::Listing listing, SessionStore::Patience patience, bool endsRestore)
{
    const std::vector<LogSession *> sessions = OpenSessions();
    std::vector<SessionStore::Listing> due;
    due.reserve(sessions.size());
    for (const LogSession *const session : sessions)
    {
        due.push_back(listing == SessionStore::Listing::MoveToTop ? listing : session->DueListing());
    }
    const bool done = mSessions.InOneStep(
        [&] {
            const bool sessionsSaved =
                std::ranges::all_of(sessions, [listing](LogSession *session) { return session->SaveChanges(listing); });
            // While windows are still created, the saved ones are more complete than the open ones.
            return sessionsSaved &&
                   (!mSavesWindows || mIsStarting || mSessions.SaveWindows(mWindows.WindowsToRestore())) &&
                   (!endsRestore || mSessions.FinishRestore());
        },
        patience
    );
    if (!done)
    {
        // The sessions that were written count as saved, but the step was undone.
        for (std::size_t i = 0; i < sessions.size(); ++i)
        {
            sessions[i]->MarkUnsaved(due[i]);
        }
    }
    return done;
}

std::vector<LogSession *> Application::OpenSessions() const
{
    std::vector<LogSession *> sessions;
    for (const MainWindow *const window : mWindows.OpenWindows())
    {
        const std::vector<LogSession *> tabs = window->Tabs()->Sessions();
        sessions.insert(sessions.end(), tabs.begin(), tabs.end());
    }
    return sessions;
}

void Application::SaveAndCloseWindows()
{
    if (std::exchange(mHasQuit, true))
    {
        return;
    }
    mSaveTimer.stop();
    const std::vector<MainWindow *> openWindows = mWindows.OpenWindows();
    if (mSessions.IsAvailable())
    {
        static_cast<void>(Save(SessionStore::Listing::MoveToTop, SessionStore::Patience::Long, mIsRestoreUnfinished));
    }
    for (MainWindow *const window : openWindows)
    {
        window->close();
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
                    .store = mSessions,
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
    connect(window, &MainWindow::savedStateChanged, this, &Application::ScheduleSave);
    ScheduleSave();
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

} // namespace logapp
