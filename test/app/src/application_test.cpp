/** Tests for how the program starts, opens files from other launches, quits and comes back. */

#include "application/application.hpp"
#include "application/cli_parser.hpp"
#include "application/file_open_events.hpp"
#include "apptest_support.hpp"
#include "models/anchor_manager.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/live_stream.hpp"
#include "session/log_session.hpp"
#include "session/session_database.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "settings/app_settings.hpp"
#include "tabs/session_archive.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "views/column_view.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QDockWidget>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QHeaderView>
#include <QMetaObject>
#include <QPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QSqlQuery>
#include <QStatusBar>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QVariant>

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr int TIMEOUT_MS = 60000;

/** The names of the tabs of each window, which tell the windows of a test apart. */
QList<QStringList> NamesOf(const std::vector<MainWindow *> &windows)
{
    QList<QStringList> names;
    for (const MainWindow *const window : windows)
    {
        QStringList tabs;
        for (const LogSession *const session : window->Tabs()->Sessions())
        {
            tabs.append(session->CustomTabLabel());
        }
        names.append(tabs);
    }
    return names;
}

/** Waits until a session has read its file. Returns whether it has the expected number of rows. */
bool WaitForRows(const LogSession *session, int rows)
{
    return QTest::qWaitFor(
        [session, rows] { return session->Model()->rowCount() == rows && !session->Source().IsActive(); }, TIMEOUT_MS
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

    void Quit()
    {
        mProgram->SaveAndCloseWindows();
        DestroyClosedWindows();
        mProgram.reset();
    }

    void QuitAndStartAgain()
    {
        Quit();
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
        folders.sessionDatabase = Database();
        return folders;
    }

    [[nodiscard]] QString Database() const
    {
        return mSessions->filePath(QStringLiteral("sessions-v1.sqlite"));
    }

    /** The first value that the database gives for a question, or nothing. */
    [[nodiscard]] QVariant Saved(const QString &sql) const
    {
        QSqlQuery query = SessionDatabase(Database()).Run(sql);
        return query.next() ? query.value(0) : QVariant();
    }

    /** Changes the database behind the back of the program. */
    void Execute(const QString &sql) const
    {
        static_cast<void>(SessionDatabase(Database()).Run(sql));
    }

    [[nodiscard]] int SavedWindowCount() const
    {
        return Saved(QStringLiteral("SELECT COUNT(*) FROM window")).toInt();
    }

    /** Destroys the program without letting it save anything, as a crash does. */
    void Crash()
    {
        mProgram.reset();
    }

    /** Opens five files in tabs of the first window, with a limit of one recent session. */
    void OpenFiveFilesWithARoomForOne()
    {
        Start();
        mProgram->Settings().SetMaxRecentSessions(1);
        MainWindow *const window = Windows().front();
        for (int i = 0; i < 5; ++i)
        {
            if (i > 0)
            {
                window->Tabs()->AddTab();
            }
            window->Opener()->Open({WriteLog(QStringLiteral("%1.jsonl").arg(i), 3)});
            QVERIFY(WaitForRows(window->ActiveSession(), 3));
        }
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
        QVERIFY(!Windows().front()->ActiveSession()->Source().Descriptor().has_value());
        QVERIFY(mPrompts->Messages().isEmpty());
    }

    void TestAllWindowsComeBackAfterAQuit()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        MainWindow *const first = Windows().front();
        QVERIFY(WaitForRows(first->ActiveSession(), 3));
        first->Tabs()->AddTab();
        first->Opener()->Open({WriteLog(QStringLiteral("b.jsonl"), 4)});
        QVERIFY(WaitForRows(first->ActiveSession(), 4));
        first->ActiveSession()->SetCustomTabLabel(QStringLiteral("second tab"));
        mProgram->OpenFiles({});
        MainWindow *const second = Windows().back();
        second->Opener()->Open({WriteLog(QStringLiteral("c.jsonl"), 5)});
        QVERIFY(WaitForRows(second->ActiveSession(), 5));
        // The session was saved when it was loaded, and this change is newer.
        second->ActiveSession()->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        const QList<QStringList> names = NamesOf(Windows());

        QuitAndStartAgain();
        QCOMPARE(NamesOf(Windows()), names);
        const std::vector<MainWindow *> windows = Windows();
        QVERIFY(windows[0]->isVisible() && windows[1]->isVisible());
        QCOMPARE(windows[0]->Tabs()->count(), 2);
        QCOMPARE(windows[0]->Tabs()->currentIndex(), 1);
        QVERIFY(WaitForRows(windows[0]->Tabs()->SessionAt(0), 3));
        QVERIFY(WaitForRows(windows[0]->Tabs()->SessionAt(1), 4));
        QVERIFY(WaitForRows(windows[1]->ActiveSession(), 5));
        QCOMPARE(windows[1]->ActiveSession()->Filters().ById().size(), std::size_t{1});
        QVERIFY(mPrompts->Messages().isEmpty());
        QTRY_COMPARE(Saved(QStringLiteral("SELECT restoring FROM state")).toInt(), 0);
    }

    void TestFileExitBringsAllWindowsBack()
    {
        Start();
        Windows().front()->ActiveSession()->SetCustomTabLabel(QStringLiteral("first"));
        mProgram->OpenFiles({});
        Windows().back()->ActiveSession()->SetCustomTabLabel(QStringLiteral("second"));
        const QList<QStringList> names = NamesOf(Windows());
        // This closes the windows one after another, before the program quits.
        QApplication::closeAllWindows();
        QVERIFY(Windows().empty());
        QuitAndStartAgain();
        QCOMPARE(NamesOf(Windows()), names);
    }

    void TestAWindowThatWasClosedBeforeStaysClosed()
    {
        Start();
        const QPointer<MainWindow> first = Windows().front();
        mProgram->OpenFiles({});
        MainWindow *const second = Windows().back();
        second->ActiveSession()->SetCustomTabLabel(QStringLiteral("second"));

        QVERIFY(first->close());
        DestroyClosedWindows();
        QVERIFY(first.isNull());
        // Files go to the window that is left, although it is not the first one.
        mProgram->OpenFiles({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QCOMPARE(Windows(), std::vector<MainWindow *>{second});
        QVERIFY(WaitForRows(second->ActiveSession(), 3));

        QuitAndStartAgain();
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
    }

    void TestAClosedWindowDoesNotComeBackAfterACrash()
    {
        Start();
        const QPointer<MainWindow> first = Windows().front();
        mProgram->OpenFiles({});
        QTRY_COMPARE_WITH_TIMEOUT(SavedWindowCount(), 2, TIMEOUT_MS);
        QVERIFY(first->close());
        DestroyClosedWindows();
        QTRY_COMPARE_WITH_TIMEOUT(SavedWindowCount(), 1, TIMEOUT_MS);
        Crash();

        Start();
        QCOMPARE(Windows().size(), std::size_t{1});
    }

    void TestTheOperatingSystemEndsTheProgram()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
        // Only Qt can emit this signal in the usual way.
        QVERIFY(QMetaObject::invokeMethod(qApp, "aboutToQuit"));
        QCOMPARE(SavedWindowCount(), 1);
        QVERIFY(!Saved(QStringLiteral("SELECT session FROM tab")).toString().isEmpty());
        QVERIFY(Windows().empty());

        // Everything is saved, so a second notice must not replace it with a program without windows.
        DestroyClosedWindows();
        QVERIFY(QMetaObject::invokeMethod(qApp, "aboutToQuit"));
        QCOMPARE(SavedWindowCount(), 1);
        QCOMPARE(mProgram->Sessions().Recent().size(), 1);
    }

    void TestTheCommandLineComesBeforeTheLastRun()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
        mProgram->OpenFiles({});
        mProgram->SaveAndCloseWindows();

        Start({.files = {WriteLog(QStringLiteral("b.jsonl"), 5)}, .disableRotationHistory = true});
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 5));
        QVERIFY(!Windows().front()->ActiveSession()->Source().Descriptor()->followRotationSiblings);
        QCOMPARE(mProgram->Sessions().Recent().size(), 2);
    }

    void TestThePreferenceTurnsRestoringOff()
    {
        Start();
        mProgram->OpenFiles({});
        mProgram->Settings().SetRestoreLastSession(false);
        QuitAndStartAgain();
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(mPrompts->Messages().isEmpty());
    }

    void TestASecondInstanceLeavesTheSavedWindowsAlone()
    {
        Start();
        mProgram->OpenFiles({});
        mProgram->SaveAndCloseWindows();
        QCOMPARE(SavedWindowCount(), 2);

        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}, .allowNewInstance = true});
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
        mProgram->SaveAndCloseWindows();
        QCOMPARE(SavedWindowCount(), 2);
        // Its sessions are saved like any others.
        QCOMPARE(mProgram->Sessions().Recent().size(), 1);
    }

    void TestEveryWindowComesBack()
    {
        constexpr std::size_t COUNT = 27;
        {
            SessionStore store(TestSettings(), Database());
            QVERIFY(store.SaveWindows(std::vector<SavedWindow>(COUNT, SavedWindow{.tabs = {{}}})));
        }

        Start();
        QCOMPARE(Windows().size(), COUNT);
    }

    void TestWindowsAndTabsComeBackAfterACrash()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
        mProgram->OpenFiles({});
        MainWindow *const second = Windows().back();
        second->Opener()->Open({WriteLog(QStringLiteral("b.jsonl"), 4)});
        QVERIFY(WaitForRows(second->ActiveSession(), 4));
        LogSession *const session = second->ActiveSession();
        session->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        QVERIFY(session->Anchors()->SetAnchor({.locator = "b.jsonl", .lineId = 1}, 2));
        session->SetCustomTabLabel(QStringLiteral("kept"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Saved(QStringLiteral("SELECT custom_title FROM tab WHERE window = 1")) == QStringLiteral("kept"), TIMEOUT_MS
        );
        Crash();

        Start();
        QCOMPARE(Windows().size(), std::size_t{2});
        QVERIFY(WaitForRows(Windows()[0]->ActiveSession(), 3));
        const LogSession *const restored = Windows()[1]->ActiveSession();
        QVERIFY(WaitForRows(restored, 4));
        QCOMPARE(restored->Filters().ById().size(), std::size_t{1});
        QCOMPARE(restored->Anchors()->Entries().size(), std::size_t{1});
        QCOMPARE(restored->CustomTabLabel(), QStringLiteral("kept"));
        QVERIFY(mPrompts->Messages().isEmpty());
    }

    void TestAFileThatIsMissingForAWhileStaysInItsSession()
    {
        const QString first = WriteLog(QStringLiteral("a.jsonl"), 3);
        const QString second = WriteLog(QStringLiteral("b.jsonl"), 4);
        Start({.files = {first, second}});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 7));
        const QString away = first + QStringLiteral(".away");
        // Windows cannot rename a file that the program has open.
        Quit();
        QVERIFY(QFile::rename(first, away));

        Start();
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 4));
        Quit();
        QVERIFY(QFile::rename(away, first));

        Start();
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 7));
    }

    void TestLiveSessionsComeBackAfterACrash()
    {
        Start();
        const QString log = WriteLog(QStringLiteral("a.jsonl"), 3);
        Windows().front()->ActiveSession()->Loader()->OpenLiveTail(log);
        mProgram->OpenFiles({});
        Windows().back()->Opener()->OpenNetworkStream(AnyLocalPort());
        QTRY_COMPARE_WITH_TIMEOUT(
            Saved(QStringLiteral("SELECT COUNT(*) FROM tab WHERE session IS NOT NULL")).toInt(), 2, TIMEOUT_MS
        );
        Crash();

        Start();
        QCOMPARE(Windows().size(), std::size_t{2});
        const LogSession *const tail = Windows()[0]->ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(tail->Model()->rowCount(), 3, TIMEOUT_MS);
        QVERIFY(tail->Source().IsLive());
        QVERIFY(Windows()[1]->ActiveSession()->Source().IsNetworkStream());
        QVERIFY(Windows()[1]->ActiveSession()->Model()->IsStreamingActive());
        QCOMPARE(mProgram->Sessions().Recent().size(), 2);
    }

    void TestACrashWhileRestoringStartsWithoutTheWindows()
    {
        OpenFiveFilesWithARoomForOne();
        mProgram->SaveAndCloseWindows();
        // The list is empty, so only the saved window keeps the sessions.
        SessionStore(TestSettings(), Database()).ClearRecent();
        Start();
        // The files are still loading, because the event loop has not run.
        Crash();

        Start();
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(!Windows().front()->ActiveSession()->Source().Descriptor().has_value());
        QCOMPARE(mPrompts->Messages().size(), 1);
        QCOMPARE(mPrompts->Messages().front().title, QStringLiteral("Windows Not Restored"));
        QCOMPARE(mProgram->Sessions().Recent().size(), 5);

        // They stay when the windows are saved again.
        QuitAndStartAgain();
        QCOMPARE(mProgram->Sessions().Recent().size(), 5);
        QVERIFY(mPrompts->Messages().isEmpty());
    }

    void TestSessionsOfWindowsThatAreNotRestoredAreListed_data()
    {
        QTest::addColumn<bool>("namesAFile");
        QTest::newRow("a file on the command line") << true;
        QTest::newRow("restoring turned off") << false;
    }

    void TestSessionsOfWindowsThatAreNotRestoredAreListed()
    {
        QFETCH(const bool, namesAFile);
        OpenFiveFilesWithARoomForOne();
        mProgram->SaveAndCloseWindows();
        SessionStore(TestSettings(), Database()).ClearRecent();

        logapp::ParsedCli commandLine;
        if (namesAFile)
        {
            commandLine.files = {WriteLog(QStringLiteral("other.jsonl"), 2)};
        }
        else
        {
            TestSettings().SetRestoreLastSession(false);
            TestStore().sync();
        }
        Start(commandLine);
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), namesAFile ? 2 : 0));
        QCOMPARE(mProgram->Sessions().Recent().size(), namesAFile ? 6 : 5);
    }

    void TestQuittingWhileARestoredFileLoadsKeepsIt()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
        Windows().front()->ActiveSession()->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        QuitAndStartAgain();
        // The file is still loading, because the event loop has not run.
        QuitAndStartAgain();

        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
        QCOMPARE(Windows().front()->ActiveSession()->Filters().ById().size(), std::size_t{1});
        QVERIFY(mPrompts->Messages().isEmpty());
    }

    void TestANetworkStreamListensAgainAtTheNextStart()
    {
        Start();
        Windows().front()->Opener()->OpenNetworkStream(AnyLocalPort());
        QuitAndStartAgain();
        QVERIFY(Windows().front()->ActiveSession()->Model()->IsStreamingActive());
        QCOMPARE(mProgram->Sessions().Recent().size(), 1);

        mProgram->Settings().SetListenAgainAtStart(false);
        QuitAndStartAgain();
        LogSession *const session = Windows().front()->ActiveSession();
        QVERIFY(session->CanStartListening());
        QVERIFY(session->Loader()->ListenError().isEmpty());
        // A tab that waits for the user does not count as loading.
        QTRY_COMPARE(Saved(QStringLiteral("SELECT restoring FROM state")).toInt(), 0);
        // Quitting without having started it must not lose the address.
        QuitAndStartAgain();
        QVERIFY(Windows().front()->ActiveSession()->CanStartListening());
        QVERIFY(Windows().front()->ActiveSession()->Loader()->StartListening());
        QCOMPARE(mProgram->Sessions().Recent().size(), 1);
    }

    /** Each change is saved on its own, so each one has to start the timer. */
    void TestEveryChangeIsSaved()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        MainWindow *const window = Windows().front();
        LogSession *const session = window->ActiveSession();
        QVERIFY(WaitForRows(session, 3));
        QTRY_COMPARE_WITH_TIMEOUT(SavedWindowCount(), 1, TIMEOUT_MS);

        const QString configuration = QStringLiteral("SELECT configuration FROM session");
        const auto changesWhat = [this](const QString &sql, const auto &change) {
            const QVariant before = Saved(sql);
            change();
            return QTest::qWaitFor([this, &sql, &before] { return Saved(sql) != before; }, TIMEOUT_MS);
        };
        LogTableView *const table = window->Tabs()->ViewAt(0)->TableView();

        QVERIFY(changesWhat(configuration, [session] {
            session->Filters().Set(
                "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
            );
        }));
        QVERIFY(changesWhat(configuration, [session] {
            session->SetHighlightRules(
                {{.name = "rule", .condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 2.0}}}}
            );
        }));
        QVERIFY(changesWhat(configuration, [session] {
            static_cast<void>(session->Anchors()->SetAnchor({.locator = "a.jsonl", .lineId = 1}, 2));
        }));
        QVERIFY(changesWhat(configuration, [session] {
            static_cast<void>(session->Anchors()->SetAnchorNote({.locator = "a.jsonl", .lineId = 1}, "note"));
        }));
        QVERIFY(changesWhat(configuration, [table] { table->sortByColumn(0, Qt::DescendingOrder); }));
        QVERIFY(changesWhat(configuration, [window] { window->Tabs()->ViewAt(0)->Columns().SetVisible(0, false); }));

        QVERIFY(changesWhat(QStringLiteral("SELECT custom_title FROM tab"), [session] {
            session->SetCustomTabLabel(QStringLiteral("renamed"));
        }));
        QVERIFY(changesWhat(QStringLiteral("SELECT COUNT(*) FROM tab"), [window] { window->Tabs()->AddTab(); }));
        QVERIFY(changesWhat(QStringLiteral("SELECT active_tab FROM window"), [window] {
            window->Tabs()->setCurrentIndex(0);
        }));
        QVERIFY(changesWhat(QStringLiteral("SELECT custom_title FROM tab WHERE position = 1"), [window] {
            window->Tabs()->tabBar()->moveTab(0, 1);
        }));
        QVERIFY(changesWhat(QStringLiteral("SELECT COUNT(*) FROM tab"), [window] {
            emit window->Tabs()->tabCloseRequested(0);
        }));
        QVERIFY(changesWhat(QStringLiteral("SELECT geometry FROM window"), [window] {
            window->resize(window->width() + 40, window->height() + 30);
        }));
        QVERIFY(changesWhat(QStringLiteral("SELECT dock_state FROM window"), [window] {
            auto *const dock = window->findChild<QDockWidget *>(QStringLiteral("histogramDock"));
            dock->setVisible(!dock->isVisible());
        }));
        QVERIFY(changesWhat(QStringLiteral("SELECT COUNT(*) FROM window"), [this] { mProgram->OpenFiles({}); }));
    }

    void TestChangesThatDoNotStopDoNotDelayTheSave()
    {
        Start();
        LogSession *const session = Windows().front()->ActiveSession();
        int changes = 0;
        QVERIFY(
            QTest::qWaitFor(
                [&] {
                    session->SetCustomTabLabel(QString::number(++changes));
                    return !Saved(QStringLiteral("SELECT custom_title FROM tab")).toString().isEmpty();
                },
                std::chrono::milliseconds(Application::SAVE_DELAY) * 3
            )
        );
    }

    void TestSavingOnTheTimerKeepsTheOrderOfRecentSessions()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        LogSession *const older = Windows().front()->ActiveSession();
        QVERIFY(WaitForRows(older, 3));
        Windows().front()->Tabs()->AddTab();
        Windows().front()->Opener()->Open({WriteLog(QStringLiteral("b.jsonl"), 4)});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 4));
        const QString newest = mProgram->Sessions().Recent().front().id;

        older->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        QTRY_VERIFY_WITH_TIMEOUT(!older->HasChangesToSave(), TIMEOUT_MS);
        QCOMPARE(mProgram->Sessions().Recent().front().id, newest);
    }

    void TestASaveThatFailsIsTriedAgain()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        LogSession *const session = Windows().front()->ActiveSession();
        QVERIFY(WaitForRows(session, 3));
        QTRY_COMPARE_WITH_TIMEOUT(SavedWindowCount(), 1, TIMEOUT_MS);
        const QString configuration = QStringLiteral("SELECT configuration FROM session");
        const QVariant before = Saved(configuration);

        // The session is written and then undone, because the windows of the same step cannot be.
        Execute(QStringLiteral("CREATE TRIGGER refuse BEFORE INSERT ON window BEGIN SELECT RAISE(ABORT, 'no'); END"));
        session->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        // Long enough for the timer to have fired, to show that nothing is written.
        QTest::qWait(std::chrono::milliseconds(Application::SAVE_DELAY) * 3 / 2);
        QCOMPARE(Saved(configuration), before);
        QVERIFY(session->HasChangesToSave());

        Execute(QStringLiteral("DROP TRIGGER refuse"));
        QTRY_VERIFY_WITH_TIMEOUT(Saved(configuration) != before, TIMEOUT_MS);
    }

    void TestTheEndOfARestoreIsRecordedLaterIfItFails()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
        mProgram->SaveAndCloseWindows();
        DestroyClosedWindows();
        const QString restoring = QStringLiteral("SELECT restoring FROM state");

        Start();
        Execute(QStringLiteral(
            "CREATE TRIGGER refuse BEFORE UPDATE ON state WHEN NEW.restoring = 0"
            " BEGIN SELECT RAISE(ABORT, 'no'); END"
        ));
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
        QCOMPARE(Saved(restoring).toInt(), 1);

        Execute(QStringLiteral("DROP TRIGGER refuse"));
        QTRY_COMPARE_WITH_TIMEOUT(Saved(restoring).toInt(), 0, TIMEOUT_MS);
    }

    void TestTheProgramGoesOnWhenSessionsCannotBeSaved()
    {
        // A folder where the database belongs cannot be opened as one.
        QVERIFY(QDir().mkpath(Database()));

        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});

        QCOMPARE(mPrompts->Messages().size(), 1);
        QCOMPARE(mPrompts->Messages().front().title, QStringLiteral("Sessions Cannot Be Saved"));
        QVERIFY(mPrompts->Messages().front().text.contains(QDir::toNativeSeparators(Database())));
        MainWindow *const window = Windows().front();
        QVERIFY(WaitForRows(window->ActiveSession(), 3));
        window->ActiveSession()->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
        );
        // The change cannot be saved, so it is not dropped without a question.
        mPrompts->AnswerNext(RecordingPrompts::Answer::Cancel);
        emit window->Tabs()->tabCloseRequested(0);
        QCOMPARE(mPrompts->Questions().size(), 1);
        QVERIFY(window->ActiveSession()->Source().Descriptor().has_value());

        // The answer is enough. The start has already said that nothing is saved.
        mPrompts->AnswerNext(RecordingPrompts::Answer::Discard);
        emit window->Tabs()->tabCloseRequested(0);
        QCOMPARE(mPrompts->Questions().size(), 2);
        QVERIFY(!window->ActiveSession()->Source().Descriptor().has_value());
    }

    void TestAStartNamesADamagedDatabase()
    {
        {
            QFile file(Database());
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("This is not a database.\n");
        }

        Start();

        QCOMPARE(mPrompts->Messages().size(), 1);
        QCOMPARE(mPrompts->Messages().front().title, QStringLiteral("Saved Sessions Are Damaged"));
        QVERIFY(mPrompts->Messages().front().text.contains(QDir::toNativeSeparators(Database())));
    }

    void TestFilesOfAnotherLaunchKeepTheOpenTab()
    {
        Start({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        MainWindow *const window = Windows().front();
        QVERIFY(WaitForRows(window->ActiveSession(), 3));
        mProgram->OpenFiles({
            .files = {WriteLog(QStringLiteral("b.jsonl"), 5)},
            .droppedCount = 2,
            .disableRotationHistory = true,
        });
        QCOMPARE(Windows().size(), std::size_t{1});
        QCOMPARE(window->Tabs()->count(), 2);
        QCOMPARE(window->Tabs()->currentIndex(), 1);
        QVERIFY(window->statusBar()->currentMessage().contains(QStringLiteral("2 additional files were dropped")));
        QVERIFY(WaitForRows(window->ActiveSession(), 5));
        QVERIFY(!window->ActiveSession()->Source().Descriptor()->followRotationSiblings);
        QCOMPARE(window->Tabs()->SessionAt(0)->Model()->rowCount(), 3);
        QVERIFY(window->Tabs()->SessionAt(0)->Source().Descriptor()->followRotationSiblings);
    }

    void TestFilesGoToTheActiveWindow()
    {
        Start();
        mProgram->OpenFiles({});
        MainWindow *const second = Windows().back();
        second->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(second));
        mProgram->OpenFiles({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QVERIFY(WaitForRows(second->ActiveSession(), 3));
        QCOMPARE(second->Tabs()->count(), 1);
    }

    void TestFilesWithoutAWindowOpenOne()
    {
        Start();
        QVERIFY(Windows().front()->close());
        mProgram->OpenFiles({.files = {WriteLog(QStringLiteral("a.jsonl"), 3)}});
        QCOMPARE(Windows().size(), std::size_t{1});
        QVERIFY(Windows().front()->isVisible());
        QVERIFY(WaitForRows(Windows().front()->ActiveSession(), 3));
    }

    void TestTheMenuOpensAWindowThatSharesTheSessions()
    {
        Start();
        Windows().front()->findChild<QAction *>(QStringLiteral("actionNewWindow"))->trigger();
        QCOMPARE(Windows().size(), std::size_t{2});
        const QPointer<MainWindow> second = Windows().back();
        QVERIFY(second->isVisible());
        second->Opener()->Open({WriteLog(QStringLiteral("a.jsonl"), 3)});
        QVERIFY(WaitForRows(second->ActiveSession(), 3));
        QCOMPARE(mProgram->Sessions().Recent().size(), 1);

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
