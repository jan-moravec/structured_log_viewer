/** Tests for how the program starts, opens files from other launches, quits and comes back. */

#include "application/application.hpp"
#include "application/cli_parser.hpp"
#include "application/file_open_events.hpp"
#include "apptest_support.hpp"
#include "models/log_model.hpp"
#include "session/live_stream.hpp"
#include "session/log_session.hpp"
#include "session/session_history_manager.hpp"
#include "session/session_loader.hpp"
#include "session/workspace_persistence.hpp"
#include "settings/app_settings.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "window/session_archive.hpp"
#include "window/session_opener.hpp"
#include "window/session_tabs.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QMetaObject>
#include <QPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

#include <cstddef>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace apptest_support;
using logapp::persistence::Workspace;
using logapp::persistence::WorkspacePersistence;

namespace
{

constexpr int TIMEOUT_MS = 60000;

QString IdOf(const MainWindow *window)
{
    return window->CaptureWorkspaceWindow().windowUuid;
}

QStringList IdsOf(const std::vector<MainWindow *> &windows)
{
    QStringList ids;
    for (const MainWindow *const window : windows)
    {
        ids.append(IdOf(window));
    }
    return ids;
}

/** Waits until a session has read its file. Returns whether it has the expected number of rows. */
bool WaitForRows(const LogSession *session, int rows)
{
    return QTest::qWaitFor(
        [session, rows] { return session->Model()->rowCount() == rows && !session->IsSessionActive(); }, TIMEOUT_MS
    );
}

/** Qt destroys a closed window only when the event loop runs. */
void DestroyClosedWindows()
{
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ApplicationTest : public QObject
{
    Q_OBJECT

private:
    /** Starts the program. All programs of a test find what the ones before them saved. */
    void Start(const logapp::ParsedCli &commandLine = {})
    {
        mProgram.reset();
        auto prompts = std::make_unique<RecordingPrompts>();
        mPrompts = prompts.get();
        const bool isPrimary = !commandLine.allowNewInstance && !commandLine.readStdin;
        mProgram = std::make_unique<Application>(Application::Environment{
            .prompts = std::move(prompts),
            .settings = std::make_unique<QSettings>(TestStore().fileName(), QSettings::IniFormat),
            .folders = Folders(),
            .timeZone = TestTimeZone(),
            .isPrimary = isPrimary,
        });
        mProgram->Start(commandLine);
    }

    void QuitAndStartAgain()
    {
        mProgram->SaveAndCloseWindows();
        DestroyClosedWindows();
        Start();
    }

    [[nodiscard]] std::vector<MainWindow *> Windows() const
    {
        return mProgram->Windows().OpenWindows();
    }

    [[nodiscard]] QString WriteLog(const QString &name, int rows) const
    {
        QFile file(mLogs->filePath(name));
        if (!file.open(QIODevice::WriteOnly))
        {
            return {};
        }
        for (int row = 0; row < rows; ++row)
        {
            file.write("{\"n\":" + QByteArray::number(row) + "}\n");
        }
        return file.fileName();
    }

    /** A stream that listens on a port that the system chooses. */
    [[nodiscard]] static NetworkStreamConfig AnyLocalPort()
    {
        NetworkStreamConfig config;
        config.protocol = NetworkStreamConfig::Protocol::Udp;
        config.bindAddress = QStringLiteral("127.0.0.1");
        return config;
    }

    /** The sessions of a test are in a folder of their own. */
    [[nodiscard]] DataFolders Folders() const
    {
        DataFolders folders = TestFolders();
        folders.sessions = QDir(mSessions->path());
        return folders;
    }

    /** What the program saved about its windows. */
    [[nodiscard]] Workspace SavedWorkspace() const
    {
        return WorkspacePersistence(QDir(mSessions->path())).Read();
    }

    std::optional<QTemporaryDir> mLogs;
    std::optional<QTemporaryDir> mSessions;
    std::unique_ptr<Application> mProgram;
    /** Belongs to the program. */
    RecordingPrompts *mPrompts = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mLogs.emplace();
        mSessions.emplace();
        QVERIFY(mLogs->isValid() && mSessions->isValid());
    }

    void cleanup()
    {
        mProgram.reset();
        mSessions.reset();
        mLogs.reset();
    }

    void TestTheFirstStartShowsOneEmptyWindow()
    {
        Start();
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(Windows().front()->isVisible());
        QCOMPARE(Windows().front()->Tabs()->count(), 1);
        QVERIFY(!Windows().front()->activeSession()->CurrentSource().has_value());
        QVERIFY(mPrompts->Messages().isEmpty());
    }

    void TestAllWindowsComeBackAfterAQuit()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        MainWindow *const first = Windows().front();
        QVERIFY(WaitForRows(first->activeSession(), 3));
        first->Tabs()->AddTab();
        first->Opener()->Open({WriteLog(QStringLiteral("b.jsonl"), 4)});
        QVERIFY(WaitForRows(first->activeSession(), 4));
        mProgram->OpenFiles({});
        MainWindow *const second = Windows().back();
        second->Opener()->Open({WriteLog(QStringLiteral("c.jsonl"), 5)});
        QVERIFY(WaitForRows(second->activeSession(), 5));
        // The session was saved when it was loaded, and this change is newer.
        second->activeSession()->SetFilter(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        const QStringList ids = IdsOf(Windows());
        QCOMPARE(ids.size(), 2);

        QuitAndStartAgain();
        QCOMPARE(IdsOf(Windows()), ids);
        const std::vector<MainWindow *> windows = Windows();
        QVERIFY(windows[0]->isVisible() && windows[1]->isVisible());
        QCOMPARE(windows[0]->Tabs()->count(), 2);
        QCOMPARE(windows[0]->Tabs()->currentIndex(), 1);
        QVERIFY(WaitForRows(windows[0]->Tabs()->SessionAt(0), 3));
        QVERIFY(WaitForRows(windows[0]->Tabs()->SessionAt(1), 4));
        QVERIFY(WaitForRows(windows[1]->activeSession(), 5));
        QCOMPARE(windows[1]->activeSession()->Filters().size(), std::size_t{1});
        QVERIFY(mPrompts->Messages().isEmpty());
    }

    void TestFileExitBringsAllWindowsBack()
    {
        Start();
        mProgram->OpenFiles({});
        const QStringList ids = IdsOf(Windows());
        // This closes the windows one after another, before the program quits.
        QApplication::closeAllWindows();
        QVERIFY(Windows().empty());
        QuitAndStartAgain();
        QCOMPARE(IdsOf(Windows()), ids);
    }

    void TestAWindowThatWasClosedBeforeStaysClosed()
    {
        Start();
        const QPointer<MainWindow> first = Windows().front();
        mProgram->OpenFiles({});
        MainWindow *const second = Windows().back();
        const QString id = IdOf(second);

        QVERIFY(first->close());
        DestroyClosedWindows();
        QVERIFY(first.isNull());
        // Files go to the window that is left, although it is not the first one.
        mProgram->OpenFiles({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QCOMPARE(Windows(), std::vector<MainWindow *>{second});
        QVERIFY(WaitForRows(second->activeSession(), 3));

        QuitAndStartAgain();
        QCOMPARE(IdsOf(Windows()), QStringList{id});
    }

    void TestTheOperatingSystemEndsTheProgram()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(Windows().front()->activeSession(), 3));
        // Only Qt can emit this signal in the usual way.
        QVERIFY(QMetaObject::invokeMethod(qApp, "aboutToQuit"));
        const Workspace saved = SavedWorkspace();
        QCOMPARE(saved.windows.size(), std::size_t{1});
        QVERIFY(!saved.windows.front().tabs.front().sessionUuid.isEmpty());
        QVERIFY(Windows().empty());

        // Everything is saved, so a second notice must not replace it with a program without windows.
        DestroyClosedWindows();
        QVERIFY(QMetaObject::invokeMethod(qApp, "aboutToQuit"));
        QCOMPARE(SavedWorkspace().generation, saved.generation);
        QCOMPARE(mProgram->History().List().size(), 1);
    }

    void TestTheCommandLineComesBeforeTheLastRun()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(Windows().front()->activeSession(), 3));
        mProgram->OpenFiles({});
        mProgram->SaveAndCloseWindows();

        Start({.files = {WriteLog(QStringLiteral("b.jsonl"), 5)}, .disableRotationHistory = true});
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(WaitForRows(Windows().front()->activeSession(), 5));
        QVERIFY(Windows().front()->activeSession()->DisableRotationHistoryOverride());
    }

    void TestThePreferenceTurnsRestoringOff()
    {
        Start();
        mProgram->OpenFiles({});
        mProgram->Settings().SetRestoreLastSession(false);
        QuitAndStartAgain();
        QCOMPARE(Windows().size(), std::size_t{1});
    }

    void TestASecondInstanceLeavesTheSavedWindowsAlone()
    {
        Start();
        mProgram->OpenFiles({});
        mProgram->SaveAndCloseWindows();
        const Workspace saved = SavedWorkspace();
        QCOMPARE(saved.windows.size(), std::size_t{2});

        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}, .allowNewInstance = true});
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(WaitForRows(Windows().front()->activeSession(), 3));
        QVERIFY(mProgram->History().OpenSessions().isEmpty());
        mProgram->SaveAndCloseWindows();
        QVERIFY(mProgram->History().OpenSessions().isEmpty());
        QCOMPARE(SavedWorkspace().generation, saved.generation);
    }

    void TestWindowsBeyondTheLimitStaySaved()
    {
        constexpr std::size_t EXTRA = 2;
        Workspace workspace;
        QStringList ids;
        for (std::size_t i = 0; i < WorkspacePersistence::DEFAULT_RESTORE_CAP + EXTRA; ++i)
        {
            ids.append(QStringLiteral("window-%1").arg(i));
            workspace.windows.push_back({.windowUuid = ids.back(), .tabs = {{}}});
        }
        QVERIFY(WorkspacePersistence(QDir(mSessions->path())).Write(std::move(workspace)));

        Start();
        QCOMPARE(Windows().size(), WorkspacePersistence::DEFAULT_RESTORE_CAP);
        mProgram->SaveAndCloseWindows();
        QStringList saved;
        for (const logapp::persistence::WorkspaceWindow &window : SavedWorkspace().windows)
        {
            saved.append(window.windowUuid);
        }
        QCOMPARE(saved, ids);
    }

    void TestOpenSessionsComeBackAfterACrash()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(Windows().front()->activeSession(), 3));
        mProgram->OpenFiles({});
        Windows().back()->Opener()->Open({WriteLog(QStringLiteral("b.jsonl"), 4)});
        QVERIFY(WaitForRows(Windows().back()->activeSession(), 4));
        Windows().back()->Tabs()->AddTab();
        Windows().back()->Opener()->Open({WriteLog(QStringLiteral("c.jsonl"), 5)});
        QVERIFY(WaitForRows(Windows().back()->activeSession(), 5));
        const QString first = Windows().front()->activeSession()->AutoSaveUuid();
        const QStringList open = mProgram->History().OpenSessions();
        QCOMPARE(open.size(), 3);
        QVERIFY(QFile::remove(mProgram->History().PathForUuid(first)));
        // The program is destroyed without saving its windows. A crash also leaves the marks of the sessions behind.
        mProgram.reset();
        QSettingsRecentsIndexStorage(TestStore()).WriteOpenSessions(open);

        Start();
        // The session without its file is left out, and no empty window stands in for it.
        QCOMPARE(Windows().size(), std::size_t{2});
        QVERIFY(WaitForRows(Windows()[0]->activeSession(), 4));
        QVERIFY(WaitForRows(Windows()[1]->activeSession(), 5));
        QCOMPARE(mProgram->History().List().size(), 2);
    }

    /** A followed file and a stream are marked as open as soon as they start, because they have no end. */
    void TestLiveSessionsComeBackAfterACrash()
    {
        Start();
        const QString log = WriteLog(QStringLiteral("a.jsonl"), 3);
        Windows().front()->activeSession()->Loader()->OpenLiveTail(log);
        mProgram->OpenFiles({});
        Windows().back()->Opener()->OpenNetworkStream(AnyLocalPort());
        const QStringList open = mProgram->History().OpenSessions();
        QCOMPARE(open.size(), 2);
        mProgram.reset();
        QSettingsRecentsIndexStorage(TestStore()).WriteOpenSessions(open);

        Start();
        QCOMPARE(Windows().size(), std::size_t{2});
        const LogSession *const tail = Windows()[0]->activeSession();
        QTRY_COMPARE_WITH_TIMEOUT(tail->Model()->rowCount(), 3, TIMEOUT_MS);
        QVERIFY(tail->IsLiveTailSession());
        QVERIFY(Windows()[1]->activeSession()->IsNetworkStream());
        QVERIFY(Windows()[1]->activeSession()->Model()->IsStreamingActive());
        QCOMPARE(mProgram->History().List().size(), 2);
    }

    void TestANetworkStreamListensAgainAtTheNextStart()
    {
        Start();
        Windows().front()->Opener()->OpenNetworkStream(AnyLocalPort());
        QuitAndStartAgain();
        QVERIFY(Windows().front()->activeSession()->Model()->IsStreamingActive());
        QCOMPARE(mProgram->History().List().size(), 1);

        mProgram->Settings().SetListenAgainAtStart(false);
        QuitAndStartAgain();
        LogSession *const session = Windows().front()->activeSession();
        QVERIFY(session->CanStartListening());
        QVERIFY(session->ListenError().isEmpty());
        // Quitting without having started it must not lose the address.
        QuitAndStartAgain();
        QVERIFY(Windows().front()->activeSession()->CanStartListening());
        QVERIFY(Windows().front()->activeSession()->Loader()->StartListening());
        QCOMPARE(mProgram->History().List().size(), 1);
    }

    void TestACrashWithVeryManySessionsBringsSomeBack()
    {
        constexpr auto LIMIT = static_cast<qsizetype>(WorkspacePersistence::DEFAULT_RESTORE_CAP);
        Start();
        mProgram->Settings().SetMaxRecentSessions(static_cast<int>(LIMIT) + 5);
        QStringList open;
        for (qsizetype i = 0; i <= LIMIT; ++i)
        {
            open.append(mProgram->History().WriteSnapshotAndPublish(
                loglib::LogConfiguration(), QString(), /*publishOpenWindow=*/false
            ));
        }
        mProgram.reset();
        QSettingsRecentsIndexStorage(TestStore()).WriteOpenSessions(open);

        Start();
        QCOMPARE(Windows().size(), WorkspacePersistence::DEFAULT_RESTORE_CAP);
        // The one that was left out can still be opened from the menu.
        QVERIFY(QFileInfo::exists(mProgram->History().PathForUuid(open.back())));
        QCOMPARE(mProgram->History().List().size(), LIMIT + 1);
    }

    void TestAFolderFullOfOldFilesIsReported()
    {
        // The start deletes 5000 files at most.
        constexpr int COUNT = 5001;
        const QDir folder(mSessions->path());
        for (int i = 0; i < COUNT; ++i)
        {
            QFile file(folder.filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".json")));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        Start();
        QVERIFY(Windows().front()->statusBar()->currentMessage().contains(QStringLiteral("orphan session files")));
        QCOMPARE(folder.entryList({QStringLiteral("*.json")}, QDir::Files).size(), 1);
    }

    void TestTheLastSessionComesBackWithoutAnyOther()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(Windows().front()->activeSession(), 3));
        // The user closed the session, and then the program ended without saving its windows.
        QVERIFY(Windows().front()->Archive()->PrepareClose(Windows().front()->activeSession()));
        Windows().front()->activeSession()->Clear();
        QVERIFY(mProgram->History().OpenSessions().isEmpty());

        Start();
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(WaitForRows(Windows().front()->activeSession(), 3));
    }

    void TestFilesOfAnotherLaunchKeepTheOpenTab()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        MainWindow *const window = Windows().front();
        QVERIFY(WaitForRows(window->activeSession(), 3));
        mProgram->OpenFiles({
            .files = {WriteLog(QStringLiteral("b.jsonl"), 5)},
            .droppedCount = 2,
            .disableRotationHistory = true,
        });
        QCOMPARE(Windows().size(), std::size_t{1});
        QCOMPARE(window->Tabs()->count(), 2);
        QCOMPARE(window->Tabs()->currentIndex(), 1);
        QVERIFY(window->statusBar()->currentMessage().contains(QStringLiteral("2 additional files were dropped")));
        QVERIFY(WaitForRows(window->activeSession(), 5));
        QVERIFY(window->activeSession()->DisableRotationHistoryOverride());
        QCOMPARE(window->Tabs()->SessionAt(0)->Model()->rowCount(), 3);
        QVERIFY(!window->Tabs()->SessionAt(0)->DisableRotationHistoryOverride());
    }

    void TestFilesGoToTheActiveWindow()
    {
        Start();
        mProgram->OpenFiles({});
        MainWindow *const second = Windows().back();
        second->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(second));
        mProgram->OpenFiles({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(second->activeSession(), 3));
        QCOMPARE(second->Tabs()->count(), 1);
    }

    void TestFilesWithoutAWindowOpenOne()
    {
        Start();
        QVERIFY(Windows().front()->close());
        mProgram->OpenFiles({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(Windows().front()->isVisible());
        QVERIFY(WaitForRows(Windows().front()->activeSession(), 3));
    }

    void TestTheMenuOpensAWindowThatSharesTheHistory()
    {
        Start();
        Windows().front()->findChild<QAction *>(QStringLiteral("actionNewWindow"))->trigger();
        QCOMPARE(Windows().size(), std::size_t{2});
        const QPointer<MainWindow> second = Windows().back();
        QVERIFY(second->isVisible());
        second->Opener()->Open({WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(WaitForRows(second->activeSession(), 3));
        QCOMPARE(mProgram->History().List().size(), 1);

        // The windows use objects of the program, so none may outlive it.
        mProgram.reset();
        QVERIFY(second.isNull());
    }

    static void TestFilesOfTheSystemWaitUntilTheyAreTaken()
    {
        QObject receiver;
        FileOpenEvents events;
        receiver.installEventFilter(&events);
        const QSignalSpy arrived(&events, &FileOpenEvents::arrived);
        QFileOpenEvent first(QStringLiteral("/logs/a.log"));
        QFileOpenEvent second(QStringLiteral("/logs/b.log"));
        QFileOpenEvent nothing((QString()));
        QVERIFY(QCoreApplication::sendEvent(&receiver, &first));
        QVERIFY(QCoreApplication::sendEvent(&receiver, &second));
        QVERIFY(QCoreApplication::sendEvent(&receiver, &nothing));
        QCOMPARE(arrived.count(), 2);
        const QStringList files = events.Take();
        QCOMPARE(files.size(), 2);
        QCOMPARE(QFileInfo(files.front()).fileName(), QStringLiteral("a.log"));
        QVERIFY(events.Take().isEmpty());
        QEvent other(QEvent::LanguageChange);
        QVERIFY(!QCoreApplication::sendEvent(&receiver, &other));
    }
};

QTEST_MAIN(ApplicationTest)

#include "application_test.moc"
