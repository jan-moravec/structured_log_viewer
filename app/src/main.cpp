#include "main_window.hpp"

#include "cli_parser.hpp"
#include "log_warning.hpp"
#include "regex_template_registry.hpp"
#include "session_history_manager.hpp"
#include "single_instance_guard.hpp"
#include "theme_control.hpp"
#include "uuid_utils.hpp"
#include "workspace_persistence.hpp"

#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/core/worker_threads.hpp>
#include <loglib/support/user_paths.hpp>

#include <jspdlog/factories.h>
#include <jspdlog/jspdlog.h>

#include <QApplication>
#include <QAtomicInt>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QMessageBox>
#include <QObject>
#include <QPointer>
#include <QProcessEnvironment>
#include <QSettings>
#include <QStatusBar>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <memory>
#include <string_view>

namespace
{

// Bound startup work for unusually large persisted workspaces.
constexpr std::size_t MAX_RESTORE_PEERS = logapp::persistence::WorkspacePersistence::DEFAULT_RESTORE_CAP;

/** The size at which the diagnostics log rotates. */
constexpr std::size_t LOG_FILE_MAX_BYTES = std::size_t{5} * 1024 * 1024; // NOLINT(*-magic-numbers)

/** The level named by SLV_LOG_LEVEL, or info when it is unset or names no level. */
[[nodiscard]] jspdlog::level LevelFromEnvironment()
{
    const auto value = loglib::EnvironmentPath("SLV_LOG_LEVEL");
    if (!value.has_value())
    {
        return jspdlog::level::info;
    }
    const std::u8string name = value->u8string();
    return jspdlog::level_from_name({reinterpret_cast<const char *>(name.data()), name.size()})
        .value_or(jspdlog::level::info);
}

/**
 * The logger that writes the program's diagnostics log, or a null logger if it cannot be made. Only one process may
 * have it, because the rotating sink is not safe for several.
 */
[[nodiscard]] jspdlog::json_logger MakeFileLogger()
{
    jspdlog::json_logger log;
    try
    {
        const std::filesystem::path directory = loglib::UserDataDirectory();
        if (directory.empty())
        {
            return log;
        }
        jspdlog::rotating_options rotation;
        rotation.max_size = LOG_FILE_MAX_BYTES;
        rotation.max_files = 3;
        jspdlog::json_options format;
        format.source.enabled = true;
        // The native string is what spdlog takes on every platform, so a folder name outside the code page works.
        const std::filesystem::path file = directory / "logs" / "structured-log-viewer.log";
        log = jspdlog::make_rotating_file_logger("app", file.native(), rotation, format);
        log.set_level(LevelFromEnvironment());
        // The log is read while the program runs, and the last lines before a crash matter.
        log.flush_on(jspdlog::level::info);
    }
    catch (const std::exception &e)
    {
        logapp::LogWarning() << "diagnostics log disabled:" << e.what();
    }
    return log;
}

// Queue macOS file-open events until a live window can receive them.
class FileOpenEventFilter : public QObject
{
public:
    explicit FileOpenEventFilter(QObject *parent = nullptr)
        : QObject(parent)
    {
    }

    [[nodiscard]] QStringList takePending()
    {
        QStringList out;
        out.swap(mPending);
        return out;
    }

    void setLiveWindow(MainWindow *window)
    {
        mLiveWindow = window;
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() != QEvent::FileOpen)
        {
            return QObject::eventFilter(watched, event);
        }
        // The event type guarantees this Qt-defined dynamic type.
        auto *fileOpen =
            static_cast<QFileOpenEvent *>(event); // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
        const QString path = fileOpen->file();
        if (path.isEmpty())
        {
            return true;
        }
        // Preserve display casing; the open queue performs deduplication.
        const QString displayPath = logapp::CanonicalDisplayPath(path);
        if (mLiveWindow != nullptr)
        {
            // OS-open requests must not replace the active investigation.
            mLiveWindow->raise();
            mLiveWindow->activateWindow();
            mLiveWindow->EnsureFreshActiveTab();
            mLiveWindow->OpenFilesForCli({displayPath});
        }
        else
        {
            mPending.append(displayPath);
        }
        return true;
    }

private:
    QStringList mPending;
    QPointer<MainWindow> mLiveWindow;
};

[[nodiscard]] int RunApplication(int argc, char *argv[])
{
    const QApplication a(argc, argv);

    QCoreApplication::setOrganizationName("jan-moravec");
    QCoreApplication::setApplicationName("StructuredLogViewer");
    QCoreApplication::setApplicationVersion(QStringLiteral(SLV_VERSION_STRING));

    // Install before event processing so early macOS opens are retained.
    FileOpenEventFilter fileOpenFilter;
    qApp->installEventFilter(&fileOpenFilter);

    // Windows hold non-owning pointers, so shared controllers outlive them.
    ThemeControl themeControl;

    // One process-wide registry keeps every window on the same template catalog.
    RegexTemplateRegistry regexTemplateRegistry;
    // Remove obsolete appearance keys only when they are present.
    {
        QSettings settings;
        if (settings.contains(QStringLiteral("appearance/style")))
        {
            settings.remove(QStringLiteral("appearance/style"));
        }
        if (settings.contains(QStringLiteral("appearance/font")))
        {
            settings.remove(QStringLiteral("appearance/font"));
        }
    }

    const logapp::ParsedCli parsed =
        logapp::ParseCli(QCoreApplication::arguments(), QProcessEnvironment::systemEnvironment());
    QStringList cliFiles = parsed.files;
    const bool allowNewInstance = parsed.allowNewInstance;
    const bool readStdin = parsed.readStdin;

    // Include early OS-open events in any single-instance forwarding.
    QCoreApplication::processEvents(QEventLoop::AllEvents, 0);
    {
        const QStringList preAcquirePending = fileOpenFilter.takePending();
        if (!preAcquirePending.isEmpty())
        {
            cliFiles.append(preAcquirePending);
        }
    }

    // Stdin is process-local, so stdin launches cannot forward to the primary.
    const bool effectiveAllowNewInstance = allowNewInstance || readStdin;
    SingleInstanceGuard instanceGuard;
    // Forward options that affect how the primary opens this launch.
    SingleInstanceGuard::LaunchFlagsBitmask launchFlags;
    if (parsed.disableRotationHistory)
    {
        launchFlags |= SingleInstanceGuard::LaunchFlags::DisableRotationHistory;
    }
    if (!instanceGuard.TryAcquire(cliFiles, effectiveAllowNewInstance, launchFlags))
    {
        return 0;
    }

    // Only the canonical primary publishes shared quit state.
    SessionHistoryManager::SetPublishingEnabled(!effectiveAllowNewInstance);

    const jspdlog::json_logger appLog = effectiveAllowNewInstance ? jspdlog::json_logger{} : MakeFileLogger();
    // Made after the level is set, so it starts with it. The clone of a null logger is null.
    const jspdlog::json_logger loglibLog = appLog.clone("loglib");
    // The log rotates across runs, so each run is marked where it starts and ends.
    appLog.info({loglib::field::VERSION, std::string_view(SLV_VERSION_STRING)}, "program started");

    // Restored filters may format timestamps during window construction.
    if (!MainWindow::InitializeTimezoneDatabase())
    {
        appLog.error("the time zone database could not be loaded");
        return 1;
    }

    // Windows use this manager during close and quit callbacks.
    SessionHistoryManager historyManager(
        SessionHistoryManager::DefaultSessionsDir(), std::make_unique<QSettingsRecentsIndexStorage>()
    );

    // Reconcile snapshots that were written without an index update.
    const SessionHistoryManager::CleanupReport cleanupReport = historyManager.CleanupOrphanFiles();

    MainWindow w(
        &themeControl, &historyManager, &regexTemplateRegistry, nullptr, MainWindow::ChromeRestore::Deferred, loglibLog
    );
    fileOpenFilter.setLiveWindow(&w);

    // Capture OS-open events delivered during startup.
    const QStringList pendingFromOs = fileOpenFilter.takePending();
    if (!pendingFromOs.isEmpty())
    {
        cliFiles.append(pendingFromOs);
    }

    // The launch override must govern every source opened below.
    w.SetRotationHistoryLaunchOverride(parsed.disableRotationHistory);

    if (!cliFiles.isEmpty())
    {
        w.OpenFilesForCli(cliFiles);
    }

    // Stdin is authoritative and replaces file opens from the same launch.
    if (readStdin)
    {
        w.OpenStdinStream();
    }

    // Peers must close before their non-owning history manager expires.
    QList<QPointer<MainWindow>> peers;

    // Compact stale pointers whenever a peer is registered.
    auto appendPeer = [&peers](MainWindow *peer) {
        peers.erase(
            std::remove_if(peers.begin(), peers.end(), [](const QPointer<MainWindow> &p) { return p.isNull(); }),
            peers.end()
        );
        peers.append(QPointer<MainWindow>(peer));
    };

    // Explicit launch inputs take precedence over workspace restoration.
    const bool restoreEnabled = SessionHistoryManager::RestoreLastSessionOnLaunch();
    bool primaryChromeApplied = false;
    if (cliFiles.isEmpty() && restoreEnabled && !allowNewInstance && !readStdin)
    {
        // Prefer grouped workspace state. Surplus windows stay deferred in
        // process memory and on the original file until a normal quit merges
        // them with newly captured windows.
        logapp::persistence::Workspace workspace;
        {
            logapp::persistence::WorkspacePersistence::RestorePlan plan =
                logapp::persistence::WorkspacePersistence::LoadForLaunch(MAX_RESTORE_PEERS);
            if (!plan.deferred.windows.empty())
            {
                logapp::LogWarning() << "Workspace has"
                                     << (plan.toRestore.windows.size() + plan.deferred.windows.size())
                                     << "windows; restoring first" << plan.toRestore.windows.size()
                                     << "and deferring the remainder until a later launch.";
            }
            workspace = std::move(plan.toRestore);
        }
        if (!workspace.windows.empty())
        {
            const std::size_t windowCount = workspace.windows.size();
            // Reuse the primary for the first record and create peers for the rest.
            for (std::size_t i = 0; i < windowCount; ++i)
            {
                MainWindow *target = nullptr;
                if (i == 0)
                {
                    target = &w;
                }
                else
                {
                    auto *peer = new MainWindow(
                        &themeControl,
                        &historyManager,
                        &regexTemplateRegistry,
                        nullptr,
                        MainWindow::ChromeRestore::Deferred,
                        loglibLog
                    );
                    peer->setAttribute(Qt::WA_DeleteOnClose);
                    appendPeer(peer);
                    target = peer;
                }
                try
                {
                    target->ApplyWorkspaceWindow(workspace.windows[i], workspace.generation);
                }
                catch (const std::exception &e)
                {
                    QMessageBox::warning(
                        target,
                        QObject::tr("Could Not Restore Session"),
                        QObject::tr("The previous window could not be restored:\n%1").arg(QString::fromUtf8(e.what()))
                    );
                }
                catch (...)
                {
                    QMessageBox::warning(
                        target,
                        QObject::tr("Could Not Restore Session"),
                        QObject::tr("The previous window could not be restored.")
                    );
                }
                const auto &restoredWindow = workspace.windows[i];
                if (restoredWindow.geometry.isEmpty() && restoredWindow.dockState.isEmpty())
                {
                    target->RestoreWindowChrome();
                }
                if (i == 0)
                {
                    primaryChromeApplied = true;
                }
                if (i != 0)
                {
                    target->show();
                }
            }
        }
        else
        {
            w.RestoreWindowChrome();
            primaryChromeApplied = true;
            // Consume the compatibility index atomically to avoid restore loops.
            QStringList previouslyOpen = SessionHistoryManager::TakeOpenWindowsAtQuit();
            if (previouslyOpen.size() > static_cast<qsizetype>(MAX_RESTORE_PEERS))
            {
                logapp::LogWarning() << "Truncating restore from" << previouslyOpen.size() << "to" << MAX_RESTORE_PEERS
                                     << "peer windows; remaining entries stay in Recent Sessions and are not "
                                        "rewritten into the open-window list.";
                previouslyOpen = previouslyOpen.mid(0, static_cast<qsizetype>(MAX_RESTORE_PEERS));
            }
            if (!previouslyOpen.isEmpty())
            {
                // Reuse the primary and discard missing compatibility entries.
                const QString primaryUuid = previouslyOpen.takeFirst();
                const QString primaryPath = historyManager.PathForUuid(primaryUuid);
                if (!primaryPath.isEmpty() && QFileInfo::exists(primaryPath))
                {
                    w.RestoreLastSessionFromPath(primaryPath);
                }
                else if (logapp::LooksLikeUuid(primaryUuid))
                {
                    historyManager.Remove(primaryUuid);
                }
                for (const QString &uuid : previouslyOpen)
                {
                    const QString peerPath = historyManager.PathForUuid(uuid);
                    if (peerPath.isEmpty() || !QFileInfo::exists(peerPath))
                    {
                        if (logapp::LooksLikeUuid(uuid))
                        {
                            historyManager.Remove(uuid);
                        }
                        continue;
                    }
                    auto *peer = new MainWindow(
                        &themeControl,
                        &historyManager,
                        &regexTemplateRegistry,
                        nullptr,
                        MainWindow::ChromeRestore::FromSettings,
                        loglibLog
                    );
                    peer->setAttribute(Qt::WA_DeleteOnClose);
                    peer->RestoreLastSessionFromPath(peerPath);
                    peer->show();
                    appendPeer(peer);
                }
            }
            else
            {
                // With no quit state, restore the most recent session.
                const auto lastPath = historyManager.LastSessionPath();
                if (lastPath.has_value())
                {
                    w.RestoreLastSessionFromPath(*lastPath);
                }
            }
        }
    }

    if (!primaryChromeApplied)
    {
        w.RestoreWindowChrome();
    }

    w.show();
    if (cleanupReport.capped)
    {
        constexpr int CAPPED_MESSAGE_TIMEOUT_MS = 8000;
        w.statusBar()->showMessage(
            QObject::tr("Cleaned up %1 orphan session files; more will be removed on the next launch.")
                .arg(cleanupReport.deletedCount),
            CAPPED_MESSAGE_TIMEOUT_MS
        );
    }

    // OS-driven quit must flush all tabs before shared services are destroyed.
    QObject::connect(&a, &QCoreApplication::aboutToQuit, &a, [&peers] {
        // Guard duplicate quit delivery.
        static QAtomicInt fired{0};
        if (fired.fetchAndOrAcquire(1) != 0)
        {
            return;
        }
        QStringList restorable;
        logapp::persistence::Workspace workspace;
        workspace.schemaVersion = logapp::persistence::WorkspacePersistence::SCHEMA_VERSION;
        // Flushing and closing windows mutates the top-level widget list.
        const QList<QWidget *> topLevels = QApplication::topLevelWidgets();

        // Save every tab, but publish one UUID per window in the compatibility index.
        for (QWidget *widget : topLevels)
        {
            auto *mw = qobject_cast<MainWindow *>(widget);
            if (mw == nullptr)
            {
                continue;
            }
            mw->AutoSaveAllHostedSessions(/*publishOpenWindow=*/false);
            const QString windowUuid = mw->RestorableActiveSessionUuid();
            if (!windowUuid.isEmpty())
            {
                restorable.append(windowUuid);
            }
            logapp::persistence::WorkspaceWindow snapshot = mw->WorkspaceSnapshotForQuit();
            // Persist Qt's stable top-level order when explicit MRU data is unavailable.
            if (!snapshot.windowUuid.isEmpty())
            {
                workspace.mruOrder.append(snapshot.windowUuid);
            }
            workspace.windows.push_back(std::move(snapshot));
        }

        // Close peers before the final batch publish can be altered by close handlers.
        for (const QPointer<MainWindow> &peer : peers)
        {
            if (peer.isNull())
            {
                continue;
            }
            peer->close();
        }

        // Publish only after every close handler has finished.
        SessionHistoryManager::AddOpenWindowUuids(restorable);
        const logapp::persistence::Workspace deferred =
            logapp::persistence::WorkspacePersistence::TakeDeferredWindows();
        workspace =
            logapp::persistence::WorkspacePersistence::MergeCapturedWithDeferred(std::move(workspace), deferred);
        (void)logapp::persistence::WorkspacePersistence::Publish(std::move(workspace));
    });

    // Route forwarded files to the active window; an empty request creates a peer.
    QObject::connect(
        &instanceGuard,
        &SingleInstanceGuard::openWindowRequested,
        &a,
        [&themeControl, &historyManager, &regexTemplateRegistry, &appendPeer, &loglibLog](
            const QStringList &files, int truncatedCount, SingleInstanceGuard::LaunchFlagsBitmask forwardedFlags
        ) {
            // Fall back from Qt's active window to any existing main window.
            MainWindow *routeTarget = nullptr;
            if (!files.isEmpty())
            {
                QWidget *active = QApplication::activeWindow();
                routeTarget = qobject_cast<MainWindow *>(active);
                if (routeTarget == nullptr)
                {
                    for (QWidget *widget : QApplication::topLevelWidgets())
                    {
                        if (auto *mw = qobject_cast<MainWindow *>(widget); mw != nullptr)
                        {
                            routeTarget = mw;
                            break;
                        }
                    }
                }
            }
            if (routeTarget != nullptr)
            {
                // Preserve a busy active tab before opening forwarded files.
                routeTarget->raise();
                routeTarget->activateWindow();
                routeTarget->SetRotationHistoryLaunchOverride(
                    forwardedFlags.testFlag(SingleInstanceGuard::LaunchFlags::DisableRotationHistory)
                );
                // Forwarded files use the same non-destructive tab routing as OS opens.
                routeTarget->EnsureFreshActiveTab();
                routeTarget->OpenFilesForCli(files);
                if (truncatedCount > 0)
                {
                    constexpr int TRUNCATION_MESSAGE_TIMEOUT_MS = 8000;
                    routeTarget->statusBar()->showMessage(
                        QObject::tr(
                            "Opened forwarded files; %n additional file(s) were dropped (single-launch limit).",
                            nullptr,
                            truncatedCount
                        ),
                        TRUNCATION_MESSAGE_TIMEOUT_MS
                    );
                }
                return;
            }
            // Empty requests and missing route targets need a fresh window.
            auto *child = new MainWindow(
                &themeControl,
                &historyManager,
                &regexTemplateRegistry,
                nullptr,
                MainWindow::ChromeRestore::FromSettings,
                loglibLog
            );
            child->setAttribute(Qt::WA_DeleteOnClose);
            child->show();
            child->raise();
            child->activateWindow();
            child->SetRotationHistoryLaunchOverride(
                forwardedFlags.testFlag(SingleInstanceGuard::LaunchFlags::DisableRotationHistory)
            );
            if (!files.isEmpty())
            {
                child->OpenFilesForCli(files);
            }
            if (truncatedCount > 0)
            {
                constexpr int TRUNCATION_MESSAGE_TIMEOUT_MS = 8000;
                child->statusBar()->showMessage(
                    QObject::tr(
                        "Opened forwarded files; %n additional file(s) were dropped (single-launch limit).",
                        nullptr,
                        truncatedCount
                    ),
                    TRUNCATION_MESSAGE_TIMEOUT_MS
                );
            }
            appendPeer(child);
        }
    );

    const int exitCode = QApplication::exec();
    appLog.info({loglib::field::EXIT_CODE, exitCode}, "program exited");
    return exitCode;
}

} // namespace

int main(int argc, char *argv[])
{
    const int code = RunApplication(argc, argv);
    (void)loglib::ShutdownWorkerThreads();
    return code;
}
