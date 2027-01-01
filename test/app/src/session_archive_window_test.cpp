#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/highlight_rules_controller.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/highlight_rules_editor.hpp"
#include "dialogs/network_stream_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "fake_source.hpp"
#include "models/anchor_manager.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"
#include "session/session_database.hpp"
#include "session/session_description.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "session_edits.hpp"
#include "session_tabs_helpers.hpp"
#include "settings/shortcut_catalog.hpp"
#include "support/qstring_path.hpp"
#include "tabs/session_archive.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "views/column_view.hpp"
#include "views/find_bar.hpp"
#include "views/goto_navigator.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/progress_strip.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QObject>
#include <QPalette>
#include <QPointF>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStackedWidget>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyleOptionViewItem>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTemporaryDir>
#include <QTest>
#include <QTextStream>
#include <QTimer>
#include <QToolBar>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QUuid>

#include <optional>
#include <string>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

namespace
{

/** Saved sessions in a folder of their own. */
struct SavedState
{
    const QTemporaryDir folder;
    SessionStore sessions{TestSettings(), folder.filePath(QStringLiteral("sessions-v1.sqlite"))};
};

/** Saves every tab of a window, as the program does when something has changed. */
void SaveTabs(const MainWindow &window)
{
    for (LogSession *const session : window.Tabs()->Sessions())
    {
        QVERIFY(session->SaveSnapshot(SessionStore::Listing::Unchanged));
    }
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionArchiveWindowTest : public QObject
{
    Q_OBJECT

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    static void init()
    {
        ResetServices();
        TestPrompts().Clear();
    }

    static void TestClosePromptSaysWhatSaveKeeps()
    {
        LogSession network(Services().Session());
        FakeSource(network).Describe(
            loglib::SourceDescriptor{
                .kind = loglib::SourceDescriptor::Kind::NetworkStream,
                .format = loglib::FormatSpec(),
                .locators = {{.path = "tcp://127.0.0.1:5170", .key = "tcp://127.0.0.1:5170"}},
            }
        );
        const QString networkText = SessionArchive::CloseExplanation(network);
        QVERIFY2(networkText.contains(QStringLiteral("where to listen")), qPrintable(networkText));

        QVERIFY2(networkText.contains(QStringLiteral("export the session as a bundle")), qPrintable(networkText));

        // Saving a stdin session writes the columns and nothing else.
        LogSession standardInput(Services().Session());
        FakeSource(standardInput)
            .Describe(
                loglib::SourceDescriptor{
                    .kind = loglib::SourceDescriptor::Kind::Stdin,
                    .format = loglib::FormatSpec(),
                    .locators = {{.path = "<stdin>", .key = "<stdin>"}},
                }
            );
        const QString stdinText = SessionArchive::CloseExplanation(standardInput);
        QVERIFY2(stdinText.contains(QStringLiteral("the columns only")), qPrintable(stdinText));
        QVERIFY2(!stdinText.contains(QStringLiteral("session settings")), qPrintable(stdinText));
    }

    static void TestFileBackedDirtyTabAutosavesOnClose()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);

        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 8);
        QVERIFY(!path.isEmpty());
        LoadFileIntoActiveTab(window, path);

        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*session);
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Autosave);

        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QVERIFY(!manager.Recent().isEmpty());
    }

    static void TestFailedAutoSaveVetoesTabCloseAndKeepsTheSession()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);

        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 8);
        QVERIFY(!path.isEmpty());
        LoadFileIntoActiveTab(window, path);

        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        const QString id = session->SessionId();
        QVERIFY(!id.isEmpty());
        MakeUnsavedChange(*session);
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Autosave);

        window.Tabs()->AddTab(/*select=*/false);
        const SaveBlocker blocker(manager.DatabasePath());
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), session);
        QCOMPARE(session->SessionId(), id);
        QVERIFY(session->HasUnsavedChanges());
    }

    static void TestFailedAutoSaveVetoesNewSession()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);

        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 8);
        QVERIFY(!path.isEmpty());
        LoadFileIntoActiveTab(window, path);

        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*session);
        const SaveBlocker blocker(manager.DatabasePath());
        window.Trigger("actionNewSession");
        QCOMPARE(window.ActiveSession(), session);
        QVERIFY(session->HasUnsavedChanges());
        QCOMPARE(window.Tabs()->count(), 1);
    }

    static void TestFailedAutoSaveVetoesLastTabClose()
    {
        const QTemporaryDir sessionsDir;
        QVERIFY(sessionsDir.isValid());
        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 8);
        QVERIFY(!path.isEmpty());
        LoadFileIntoActiveTab(window, path);

        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        const QString id = session->SessionId();
        QVERIFY(!id.isEmpty());
        MakeUnsavedChange(*session);
        const SaveBlocker blocker(manager.DatabasePath());
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.ActiveSession(), session);
        QCOMPARE(session->SessionId(), id);
    }

    static void TestCancelCloseTabPreservesSessionIdentity()
    {
        TestWindow window;
        LogSession *first = window.ActiveSession();
        QVERIFY(first != nullptr);
        if (first == nullptr)
        {
            return;
        }
        const SessionInstanceId id = first->InstanceId();
        MakeUnsavedChange(*first);
        QCOMPARE(first->CloseDecision(), SessionCloseDecision::Prompt);

        window.Tabs()->AddTab(/*select=*/false);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), first);
        QCOMPARE(first->InstanceId(), id);
        QVERIFY(first->HasUnsavedChanges());
    }

    static void TestCancelNewSessionLeavesCurrentSessionSelected()
    {
        TestWindow window;
        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*session);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.Trigger("actionNewSession");
        QCOMPARE(window.ActiveSession(), session);
        QVERIFY(session->HasUnsavedChanges());
        QCOMPARE(window.Tabs()->count(), 1);
    }

    static void TestCancelLastTabCloseKeepsSession()
    {
        TestWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*session);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.ActiveSession(), session);
        QVERIFY(session->HasUnsavedChanges());
    }

    static void TestCancelSecondPromptAbortsWholeQuit()
    {
        TestWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        LogSession *first = window.ActiveSession();
        QVERIFY(first != nullptr);
        if (first == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*first);
        window.Tabs()->AddTab();
        LogSession *second = window.ActiveSession();
        QVERIFY(second != nullptr && second != first);
        if (second == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*second);

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        QVERIFY(!window.close());
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), first);
        QCOMPARE(window.Tabs()->SessionAt(1), second);
        QVERIFY(first->HasUnsavedChanges());
        QVERIFY(second->HasUnsavedChanges());
    }

    static void TestDirtyBusyTabCancelLeavesWorkersRunning()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString gzipPath = WriteGzipJsonl(temp.filePath(QStringLiteral("busy.jsonl.gz")), 12000);
        QVERIFY(!gzipPath.isEmpty());

        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        window.Opener()->Open({gzipPath});
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        if (sessionA == nullptr)
        {
            return;
        }
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        MakeUnsavedChange(*sessionA);

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), sessionA);
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        QVERIFY(sessionA->HasUnsavedChanges());

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
    }

    static void TestDirtyBusyTabDiscardDrainsWorkers()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString gzipPath = WriteGzipJsonl(temp.filePath(QStringLiteral("busy.jsonl.gz")), 12000);
        QVERIFY(!gzipPath.isEmpty());

        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        window.Opener()->Open({gzipPath});
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        if (sessionA == nullptr)
        {
            return;
        }
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        MakeUnsavedChange(*sessionA);

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        QVERIFY(window.Archive()->PrepareClose(sessionA));
        QVERIFY2(sessionA->Loader()->IsOpeningFile(), "The close prompt must complete before workers are cancelled.");

        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.Tabs()->IndexOf(sessionA), -1);
        LogSession *remaining = window.ActiveSession();
        QVERIFY(remaining != nullptr);
        if (remaining == nullptr)
        {
            return;
        }
        QVERIFY(!remaining->Loader()->IsOpeningFile());
        QVERIFY(!remaining->Exporter()->IsRunning());
    }

    static void TestTabsThatCannotComeBackAreReported()
    {
        const QTemporaryDir logs;
        const QTemporaryDir sessions;
        QVERIFY(logs.isValid() && sessions.isValid());
        const QString database = sessions.filePath(QStringLiteral("sessions-v1.sqlite"));
        SessionStore store(TestSettings(), database);
        const QString damaged = SaveListedSession(store, {});
        static_cast<void>(SessionDatabase(database).Run(
            QStringLiteral("UPDATE session SET configuration = '{\"columns\": [' WHERE id = ?"), {damaged}
        ));
        SavedWindow saved;
        {
            TestWindow window(nullptr, &store);
            LoadFileIntoActiveTab(window, WriteJsonlFixture(logs.filePath(QStringLiteral("log.jsonl")), 5));
            saved = window.CaptureWindow();
        }
        QCOMPARE(saved.tabs.size(), std::size_t{1});
        saved.tabs.insert(saved.tabs.begin(), {.session = damaged, .title = {}, .customTitle = {}});
        saved.tabs.push_back({.session = QStringLiteral("gone"), .title = {}, .customTitle = {}});

        TestWindow window(nullptr, &store);
        window.ShowRestoreProblems(window.RestoreWindow(saved));
        QCOMPARE(window.Tabs()->count(), 3);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        const RecordingPrompts::Message &message = TestPrompts().Messages().first();
        QCOMPARE(message.title, QStringLiteral("Could Not Restore All Tabs"));
        QVERIFY(message.text.contains(QStringLiteral("Tab 1:")));
        QVERIFY(!message.text.contains(QStringLiteral("Tab 2:")));
        QVERIFY(message.text.contains(QStringLiteral("Tab 3:")));
        // The tab in between is not affected.
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(1)->Model()->rowCount(), 5, 60000);
    }

    static void TestWorkspaceRestoreRoundTrip()
    {
        SavedState state;
        QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString filePath = WriteJsonlFixture(logs.filePath(QStringLiteral("static.jsonl")), 5);
        const QString tailPath = WriteJsonlFixture(logs.filePath(QStringLiteral("tail.jsonl")), 4);
        QVERIFY(!filePath.isEmpty() && !tailPath.isEmpty());

        SavedWindow captured;
        {
            TestWindow source(nullptr, &state.sessions);
            LoadFileIntoActiveTab(source, filePath);
            source.Tabs()->AddTab();

            source.Tabs()->AddTab();
            source.ActiveSession()->Loader()->OpenLiveTail(tailPath);
            QTRY_COMPARE_WITH_TIMEOUT(source.ActiveSession()->Model()->rowCount(), 4, 60000);

            source.Tabs()->AddTab();
            loglib::SourceDescriptor network;
            network.kind = loglib::SourceDescriptor::Kind::NetworkStream;
            network.locators = {{.path = std::string{"tcp://127.0.0.1:0"}, .key = std::string{"tcp://127.0.0.1:0"}}};
            FakeSource(*source.ActiveSession()).Describe(network);

            source.Tabs()->AddTab();
            loglib::SourceDescriptor stdinSource;
            stdinSource.kind = loglib::SourceDescriptor::Kind::Stdin;
            stdinSource.locators = {{.path = std::string{"<stdin>"}, .key = std::string{"<stdin>"}}};
            FakeSource(*source.ActiveSession()).Describe(stdinSource);

            source.Tabs()->setCurrentIndex(0);
            SaveTabs(source);
            captured = source.CaptureWindow();
            // The window keeps the sessions that are not in Recent Sessions.
            QVERIFY(state.sessions.SaveWindows({captured}));
        }
        QCOMPARE(captured.tabs.size(), std::size_t{5});
        QVERIFY(!captured.tabs[0].session.isEmpty());
        QVERIFY(captured.tabs[1].session.isEmpty());
        QVERIFY(!captured.tabs[2].session.isEmpty());
        QVERIFY(!captured.tabs[3].session.isEmpty());
        // The other end of standard input is gone, so only the name of such a tab is kept.
        QVERIFY(captured.tabs[4].session.isEmpty());
        captured.tabs.push_back({.session = QStringLiteral("gone"), .title = {}, .customTitle = {}});

        TestWindow restored(nullptr, &state.sessions);
        const QStringList problems = restored.RestoreWindow(captured);
        QVERIFY2(problems.size() == 1, qPrintable(problems.join(QLatin1Char('\n'))));
        QCOMPARE(restored.Tabs()->count(), 6);
        QCOMPARE(restored.Tabs()->currentIndex(), 0);

        LogSession *restoredFile = restored.Tabs()->SessionAt(0);
        QVERIFY(restoredFile != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(restoredFile->Model() != nullptr && restoredFile->Model()->rowCount() > 0, 60000);
        QVERIFY(!restoredFile->Source().IsLive());

        QVERIFY(!restored.Tabs()->SessionAt(1)->Source().Descriptor().has_value());

        LogSession *restoredTail = restored.Tabs()->SessionAt(2);
        QVERIFY(restoredTail != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(restoredTail->Model() != nullptr && restoredTail->Model()->rowCount() > 0, 60000);
        QVERIFY(restoredTail->Source().IsLive());
        QVERIFY(restoredTail->Source().Descriptor().has_value());
        QCOMPARE(restoredTail->Source().Descriptor()->kind, loglib::SourceDescriptor::Kind::File);

        LogSession *restoredNetwork = restored.Tabs()->SessionAt(3);
        QVERIFY(restoredNetwork != nullptr);
        QVERIFY(restoredNetwork->Source().IsNetworkStream());
        QVERIFY(restoredNetwork->Model()->IsStreamingActive());
        QCOMPARE(restoredNetwork->Model()->rowCount(), 0);

        QVERIFY(!restored.Tabs()->SessionAt(4)->Source().Descriptor().has_value());
        QVERIFY(!restored.Tabs()->SessionAt(5)->Source().Descriptor().has_value());
    }

    static void TestClosedWindowReportsItsTabs()
    {
        SavedState state;
        QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString firstPath = WriteJsonlFixture(logs.filePath(QStringLiteral("first.jsonl")), 4);
        const QString secondPath = WriteJsonlFixture(logs.filePath(QStringLiteral("second.jsonl")), 5);
        QVERIFY(!firstPath.isEmpty() && !secondPath.isEmpty());

        TestWindow window(nullptr, &state.sessions);
        LoadFileIntoActiveTab(window, firstPath);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, secondPath);

        const SavedWindow beforeClose = window.CaptureWindow();
        QCOMPARE(beforeClose.tabs.size(), std::size_t{2});
        QVERIFY(!beforeClose.tabs[0].session.isEmpty());
        QVERIFY(!beforeClose.tabs[1].session.isEmpty());

        SavedWindow closed;
        connect(&window, &MainWindow::windowClosed, &window, [&closed](const SavedWindow &snapshot) {
            closed = snapshot;
        });
        QVERIFY(window.close());
        QCoreApplication::processEvents();

        QCOMPARE(closed.tabs.size(), std::size_t{2});
        QCOMPARE(closed.tabs[0].session, beforeClose.tabs[0].session);
        QCOMPARE(closed.tabs[1].session, beforeClose.tabs[1].session);
        // The closed window no longer has them, so it is not saved with them again.
        QVERIFY(window.ActiveSession()->SessionId().isEmpty());
    }

    static void TestALiveTailContinuesAfterAQuit()
    {
        SavedState state;
        const QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString path = WriteJsonlFixture(logs.filePath(QStringLiteral("tail.jsonl")), 4);
        QVERIFY(!path.isEmpty());

        SavedWindow closed;
        loglib::SessionView view;
        {
            TestWindow window(nullptr, &state.sessions);
            window.ActiveSession()->Loader()->OpenLiveTail(path);
            LogSession *session = window.ActiveSession();
            QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 4, 60000);
            window.ActiveSession()->Filters().Set(
                "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0}}}
            );
            view = session->View();
            connect(&window, &MainWindow::windowClosed, &window, [&closed](const SavedWindow &snapshot) {
                closed = snapshot;
            });
            QVERIFY(window.close());
        }
        QCOMPARE(closed.tabs.size(), std::size_t{1});
        QCOMPARE(state.sessions.Recent().size(), 1);
        QCOMPARE(state.sessions.Recent().front().id, closed.tabs[0].session);

        TestWindow restored(nullptr, &state.sessions);
        QVERIFY(restored.RestoreWindow(closed).isEmpty());
        const LogSession *session = restored.ActiveSession();
        QVERIFY(session->Source().IsLive());
        QCOMPARE(session->View().expression, view.expression);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 4, 60000);

        QVERIFY(AppendText(path, "{\"n\":5}\n"));
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        QCOMPARE(state.sessions.Recent().size(), 1);
    }

    static void TestWorkspaceRestoreRotationFamilyAndSiblingTab()
    {
        SavedState state;
        QTemporaryDir logs;
        QVERIFY(logs.isValid());
        const QString primary = WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl")), 3);
        QVERIFY(!WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl.1")), 2).isEmpty());
        QVERIFY(!WriteJsonlFixture(logs.filePath(QStringLiteral("app.jsonl.2")), 2).isEmpty());
        const QString sibling = WriteJsonlFixture(logs.filePath(QStringLiteral("other.jsonl")), 4);
        QVERIFY(!primary.isEmpty() && !sibling.isEmpty());

        SavedWindow captured;
        {
            TestWindow source(nullptr, &state.sessions);
            LogModel *primaryModel = source.ActiveSession() != nullptr ? source.ActiveSession()->Model() : nullptr;
            QVERIFY(primaryModel != nullptr);
            const QSignalSpy primarySpy(primaryModel, &LogModel::streamingFinished);
            QCOMPARE(source.Opener()->Open({primary}), SessionOpener::Outcome::OpenedLogs);
            QTRY_VERIFY_WITH_TIMEOUT(primarySpy.count() >= 1, 60000);
            LogSession *rotated = source.ActiveSession();
            QVERIFY(rotated != nullptr);
            QTRY_VERIFY_WITH_TIMEOUT(
                rotated->Source().Descriptor().has_value() && rotated->Source().Descriptor()->locators.size() >= 2, 8000
            );
            QCOMPARE(rotated->Source().Descriptor()->kind, loglib::SourceDescriptor::Kind::File);

            source.Tabs()->AddTab();
            LoadFileIntoActiveTab(source, sibling);

            captured = source.CaptureWindow();
        }
        QCOMPARE(captured.tabs.size(), std::size_t{2});
        QVERIFY(!captured.tabs[0].session.isEmpty());
        QVERIFY(!captured.tabs[1].session.isEmpty());

        TestWindow restored(nullptr, &state.sessions);
        QVERIFY(restored.RestoreWindow(captured).isEmpty());
        QCOMPARE(restored.Tabs()->count(), 2);

        LogSession *restoredRotated = restored.Tabs()->SessionAt(0);
        QVERIFY(restoredRotated != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            restoredRotated->Model() != nullptr && restoredRotated->Model()->rowCount() >= 5, 8000
        );
        QVERIFY(restoredRotated->Source().Descriptor().has_value());
        QVERIFY2(
            restoredRotated->Source().Descriptor()->locators.size() >= 2,
            "restored rotation tab must reopen every companion locator"
        );

        LogSession *restoredSibling = restored.Tabs()->SessionAt(1);
        QVERIFY(restoredSibling != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            restoredSibling->Model() != nullptr && restoredSibling->Model()->rowCount() > 0, 60000
        );
    }

    static void TestWorkspaceRestoreEmptyTabsWithSavedChromeDoesNotCrash()
    {
        SavedWindow window;
        window.activeTab = 2;
        window.tabs = {
            {.session = {}, .title = QStringLiteral("app.log"), .customTitle = {}},
            {.session = {}, .title = QStringLiteral("tcp://127.0.0.1:9000"), .customTitle = {}},
            {.session = {}, .title = QStringLiteral("<stdin>"), .customTitle = {}},
        };

        TestWindow chromeSource;
        auto *histogram = chromeSource.findChild<QDockWidget *>(QStringLiteral("histogramDock"));
        QVERIFY2(histogram != nullptr, "MainWindow must own histogramDock");
        histogram->show();
        window.geometry = chromeSource.saveGeometry();
        window.dockState = chromeSource.saveState();
        QVERIFY(!window.dockState.isEmpty());

        TestWindow restored(nullptr, nullptr, nullptr, MainWindow::ChromeRestore::Deferred);
        QVERIFY(restored.RestoreWindow(window).isEmpty());
        restored.show();
        QCoreApplication::processEvents();
        QCOMPARE(restored.Tabs()->count(), 3);
        QCOMPARE(restored.Tabs()->currentIndex(), 2);
        QCOMPARE(restored.Tabs()->tabText(0), QStringLiteral("app.log"));
        QCOMPARE(restored.Tabs()->tabText(1), QStringLiteral("tcp://127.0.0.1:9000"));
        QCOMPARE(restored.Tabs()->tabText(2), QStringLiteral("<stdin>"));

        TestWindow restoredVisible;
        restoredVisible.show();
        QCoreApplication::processEvents();
        QVERIFY(restoredVisible.RestoreWindow(window).isEmpty());
        QCoreApplication::processEvents();
        QCOMPARE(restoredVisible.Tabs()->count(), 3);
        QCOMPARE(restoredVisible.Tabs()->currentIndex(), 2);
        QCOMPARE(restoredVisible.Tabs()->tabText(0), QStringLiteral("app.log"));
        QCOMPARE(restoredVisible.Tabs()->tabText(1), QStringLiteral("tcp://127.0.0.1:9000"));
        QCOMPARE(restoredVisible.Tabs()->tabText(2), QStringLiteral("<stdin>"));
    }

    /** Quitting while files load must save the one that is opening, not only those before and after it. */
    static void TestASessionSavedWhileItLoadsNamesTheFileBeingOpened()
    {
        const QTemporaryDir dir;
        const QTemporaryDir sessionsDir;
        QVERIFY(dir.isValid());
        QVERIFY(sessionsDir.isValid());
        QStringList files;
        for (const QString &name : {QStringLiteral("a.jsonl"), QStringLiteral("b.jsonl"), QStringLiteral("c.jsonl")})
        {
            files.append(WriteJsonlFixture(dir.filePath(name), 5));
        }

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);
        const LogSession *session = window.ActiveSession();
        std::vector<loglib::SourceLocator> saved;
        const QMetaObject::Connection onFinished =
            connect(session->Model(), &LogModel::streamingFinished, &window, [&] {
                if (saved.empty())
                {
                    QVERIFY(window.ActiveSession()->SaveSnapshot(SessionStore::Listing::Unchanged));
                    saved = SavedConfiguration(manager, session->SessionId()).source->locators;
                }
            });
        window.Opener()->Open(files, SessionOpener::Mode::AddToTab);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 15, 60000);
        disconnect(onFinished);
        QCOMPARE(saved.size(), std::size_t{3});
    }

    static void TestUndoKeepsTheRotatedFilesIfSavingFails()
    {
        const QTemporaryDir dir;
        const QTemporaryDir sessionsDir;
        QVERIFY(dir.isValid());
        QVERIFY(sessionsDir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("app.log")), 5);
        QVERIFY(!WriteJsonlFixture(dir.filePath(QStringLiteral("app.log.1")), 5).isEmpty());

        SessionStore manager(TestSettings(), sessionsDir.filePath(QStringLiteral("sessions-v1.sqlite")));
        TestWindow window(nullptr, &manager);
        const LogSession *const session = window.ActiveSession();
        window.Opener()->Open({log});
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 10, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!session->Source().IsActive(), 60000);
        AddContainsFilter(window, QStringLiteral("1"));
        QCOMPARE(session->CloseDecision(), SessionCloseDecision::Autosave);

        // Undo saves the session first. When that fails, nothing changes and Undo stays available.
        const SaveBlocker blocker(manager.DatabasePath());
        window.Trigger("actionUndoRotationExpansion");
        QCOMPARE(session->Model()->rowCount(), 10);
        QVERIFY(window.Action("actionUndoRotationExpansion")->isEnabled());
        QCOMPARE(session->Loader()->FilesBeforeRotation(), QStringList{log});
    }

    /** The folder name has letters outside the code page of a Western Windows, and the session file is in it too. */
    static void TestSavedSessionOpensItsLog()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString folder = dir.filePath(QStringLiteral("\u017Eurn\u00E1l & \u65E5\u672C"));
        QVERIFY(QDir().mkpath(folder));
        const QString log = WriteJsonlFixture(QDir(folder).filePath(QStringLiteral("log.jsonl")), 10);
        const QString session = QDir(folder).filePath(QStringLiteral("session.json"));

        TestWindow source;
        LoadFileIntoActiveTab(source, log);
        source.ActiveSession()->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 3.0, .max = 6.0}}}
        );
        source.Tabs()->ViewAt(0)->TableView()->sortByColumn(0, Qt::DescendingOrder);
        source.ActiveSession()->SaveToFile(session, loglib::SaveScope::Full);
        QVERIFY(QFile::exists(session));

        TestWindow window;
        QCOMPARE(
            window.Opener()->Open({session}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::OpenedSession
        );
        QCOMPARE(window.Tabs()->count(), 1);
        const LogSession *opened = window.ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(opened->Model()->rowCount(), 10, 60000);
        QTRY_COMPARE_WITH_TIMEOUT(opened->FilterProxy()->rowCount(), 4, 60000);
        QTRY_COMPARE_WITH_TIMEOUT(opened->FilterProxy()->SortColumn(), 0, 60000);
        QCOMPARE(opened->FilterProxy()->SortOrder(), Qt::DescendingOrder);
    }

    static void TestSavedSessionKeepsTheLogOfABusyTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = WriteJsonlFixture(dir.filePath(QStringLiteral("first.jsonl")), 3);
        const QString second = WriteJsonlFixture(dir.filePath(QStringLiteral("second.jsonl")), 5);
        const QString session = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, second);
        window.ActiveSession()->SaveToFile(session, loglib::SaveScope::Full);
        window.ActiveSession()->Clear();
        LoadFileIntoActiveTab(window, first);

        QCOMPARE(window.Opener()->Open({session}), SessionOpener::Outcome::OpenedSession);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0)->Model()->rowCount(), 3);
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(1)->Model()->rowCount(), 5, 60000);
        QCOMPARE(QFileInfo(LabelsOf(*window.Tabs()->SessionAt(1)).sourceLabel).fileName(), "second.jsonl");
    }

    static void TestLoadingASessionAsksAboutUnsavedChanges()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString path = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.ActiveSession()->SaveToFile(path, loglib::SaveScope::Full);
        window.Trigger("actionNewSession");
        LogSession *session = window.ActiveSession();
        QCOMPARE(session->Model()->columnCount(), 0);
        MakeUnsavedChange(*session);

        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        window.Opener()->LoadConfiguration(path);
        QCOMPARE(session->Model()->columnCount(), 0);
        QVERIFY(session->HasUnsavedChanges());

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.Opener()->LoadConfiguration(path);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        QCOMPARE(window.Tabs()->count(), 1);
        QVERIFY(!session->HasUnsavedChanges());
    }

    /** Opening a file on another computer signs in to it, so a session file must not do that without asking. */
    static void TestSessionWithNetworkFilesIsNotOpenedUnasked()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("session.json"));
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "Message", .keys = {"message"}});
        configuration.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = {{.path = "//server.invalid/share/log.jsonl", .key = "//server.invalid/share/log.jsonl"}},
        };
        loglib::SaveConfiguration(configuration, logapp::QStringToFsPath(path), loglib::SaveScope::Full);

        TestWindow window;
        // Suppressed dialogs answer with No.
        QCOMPARE(window.Opener()->Open({path}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::Cancelled);
        window.Opener()->LoadConfiguration(path);
        QCOMPARE(window.ActiveSession()->Model()->columnCount(), 0);
        QVERIFY(!window.ActiveSession()->Source().Descriptor().has_value());
    }

    /** The path only looks like one on another computer, so the test needs no network. */
    static void TestNetworkFilesOpenAfterTheQuestionIsAnswered()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
#ifdef Q_OS_WIN
        const QString path = QStringLiteral("//./") + log;
#else
        const QString path = QStringLiteral("/") + log;
#endif
        QVERIFY(QFile::exists(path));
        const QString one = dir.filePath(QStringLiteral("one.json"));
        const QString two = dir.filePath(QStringLiteral("two.json"));
        const loglib::SourceLocator locator{.path = path.toStdString(), .key = path.toStdString()};
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "n", .keys = {"n"}});
        configuration.source =
            loglib::SourceDescriptor{.kind = loglib::SourceDescriptor::Kind::File, .locators = {locator}};
        loglib::SaveConfiguration(configuration, logapp::QStringToFsPath(one), loglib::SaveScope::Full);
        configuration.source->locators.push_back(
            {.path = "//server.invalid/share/log.jsonl", .key = "//server.invalid/share/log.jsonl"}
        );
        loglib::SaveConfiguration(configuration, logapp::QStringToFsPath(two), loglib::SaveScope::Full);

        TestWindow window;
        QCOMPARE(window.Opener()->Open({two}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::Cancelled);
        QCOMPARE(TestPrompts().Questions().size(), 1);
        const UserPrompts::Question refused = TestPrompts().Questions().constLast();
        QVERIFY(refused.text.contains(QStringLiteral("another computer")));
        QVERIFY(!refused.acceptIsDefault);
        QCOMPARE(refused.explanation, path);
        QVERIFY(refused.details.contains(QStringLiteral("//server.invalid/share/log.jsonl")));
        QCOMPARE(window.ActiveSession()->Model()->columnCount(), 0);

        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        QCOMPARE(window.Opener()->Open({one}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::OpenedSession);
        QCOMPARE(TestPrompts().Questions().constLast().explanation, path);
        QTRY_COMPARE_WITH_TIMEOUT(window.ActiveSession()->Model()->rowCount(), 5, 60000);
    }

    static void TestFilesAreOpenedFromTheMenu()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);

        TestWindow window;
        Trigger(window, "actionOpen");
        QCOMPARE(TestPrompts().FileChoices().size(), 1);
        QVERIFY(!window.ActiveSession()->Source().Descriptor().has_value());

        TestPrompts().ChooseNext({log});
        Trigger(window, "actionOpen");
        QTRY_COMPARE_WITH_TIMEOUT(window.ActiveSession()->Model()->rowCount(), 5, 60000);

        // The next choice starts in the folder of the last one.
        Trigger(window, "actionOpenLogStream");
        QCOMPARE(QDir(TestPrompts().FileChoices().constLast().folder), QDir(dir.path()));
        QCOMPARE(window.Tabs()->count(), 1);
    }

    static void TestAStreamFromTheMenuKeepsTheOpenLog()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString followed = WriteJsonlFixture(dir.filePath(QStringLiteral("followed.jsonl")), 3);

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        TestPrompts().ChooseNext({followed});
        Trigger(window, "actionOpenLogStream");
        QCOMPARE(window.Tabs()->count(), 2);
        QVERIFY(window.ActiveSession()->Source().IsLive());
        QTRY_COMPARE_WITH_TIMEOUT(window.ActiveSession()->Model()->rowCount(), 3, 60000);
        QCOMPARE(window.Tabs()->SessionAt(0)->Model()->rowCount(), 5);
    }

    static void TestASessionIsSavedAndLoadedFromTheMenu()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString session = dir.filePath(QStringLiteral("session.json"));
        const QString columns = dir.filePath(QStringLiteral("columns.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        MakeUnsavedChange(*window.ActiveSession());
        Trigger(window, "actionSaveSession");
        QVERIFY2(window.ActiveSession()->HasUnsavedChanges(), "nothing was saved, because no file was chosen");

        TestPrompts().ChooseNext({session});
        Trigger(window, "actionSaveSession");
        QVERIFY(!window.ActiveSession()->HasUnsavedChanges());
        TestPrompts().ChooseNext({columns});
        Trigger(window, "actionSaveConfiguration");
        QVERIFY(loglib::LoadConfiguration(logapp::QStringToFsPath(session)).source.has_value());
        QVERIFY(!loglib::LoadConfiguration(logapp::QStringToFsPath(columns)).source.has_value());

        window.Trigger("actionNewSession");
        QCOMPARE(window.ActiveSession()->Model()->rowCount(), 0);
        TestPrompts().ChooseNext({session});
        Trigger(window, "actionLoadConfiguration");
        QTRY_COMPARE_WITH_TIMEOUT(window.ActiveSession()->Model()->rowCount(), 5, 60000);
        QVERIFY(TestPrompts().Messages().isEmpty());
    }

    static void TestAFailedSaveIsReportedAndKeepsTheChanges()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("no such folder/session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        MakeUnsavedChange(*window.ActiveSession());
        for (const char *action : {"actionSaveSession", "actionSaveConfiguration"})
        {
            TestPrompts().Clear();
            TestPrompts().ChooseNext({path});
            Trigger(window, action);
            QCOMPARE(TestPrompts().Messages().size(), 1);
            QCOMPARE(TestPrompts().Messages().constFirst().severity, UserPrompts::Severity::Warning);
        }
        QVERIFY(window.ActiveSession()->HasUnsavedChanges());
    }

    /** Standard input cannot be read again, so a file that names it would be useless. */
    static void TestSavingAStandardInputSessionAsksFirst()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        FakeSource(*window.ActiveSession())
            .Describe(
                loglib::SourceDescriptor{
                    .kind = loglib::SourceDescriptor::Kind::Stdin,
                    .format = loglib::FormatSpec(),
                    .locators = {{.path = "<stdin>", .key = "<stdin>"}},
                }
            );
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        Trigger(window, "actionSaveSession");
        QCOMPARE(TestPrompts().Questions().size(), 1);
        QVERIFY(TestPrompts().FileChoices().isEmpty());

        TestPrompts().AnswerNext(UserPrompts::Answer::Accept);
        TestPrompts().ChooseNext({path});
        Trigger(window, "actionSaveSession");
        const loglib::LogConfiguration saved = loglib::LoadConfiguration(logapp::QStringToFsPath(path));
        QCOMPARE(saved.columns.size(), static_cast<std::size_t>(1));
        QVERIFY(!saved.source.has_value());
    }

    static void TestABrokenRecentSessionLeavesTheList()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString database = dir.filePath(QStringLiteral("sessions-v1.sqlite"));
        SessionStore store(TestSettings(), database);
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "n", .keys = {"n"}});
        const QString damaged = SaveListedSession(store, configuration);
        static_cast<void>(SessionDatabase(database).Run(QStringLiteral("UPDATE session SET configuration = '{'")));

        TestWindow window(nullptr, &store);
        window.Opener()->OpenRecent(QStringLiteral("gone"));
        QCOMPARE(TestPrompts().Messages().size(), 1);
        window.Opener()->OpenRecent(damaged);
        QCOMPARE(TestPrompts().Messages().size(), 2);
        QVERIFY(store.Recent().isEmpty());
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.ActiveSession()->Model()->columnCount(), 0);
    }

    static void TestDamagedSessionKeepsTheTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString path = dir.filePath(QStringLiteral("session.json"));
        QVERIFY(AppendText(path, "{\"version\": 1, \"columns\": ["));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        LogSession *session = window.ActiveSession();
        MakeUnsavedChange(*session);

        window.Opener()->LoadConfiguration(path);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QCOMPARE(TestPrompts().Messages().constFirst().severity, UserPrompts::Severity::Warning);
        QVERIFY(TestPrompts().Messages().constFirst().text.contains(QStringLiteral("session.json")));
        QCOMPARE(window.ActiveSession(), session);
        QCOMPARE(session->Model()->rowCount(), 5);
        QVERIFY(session->HasUnsavedChanges());
    }

    static void TestColumnsAppliedToAnOpenLogKeepItsSource()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString columns = dir.filePath(QStringLiteral("columns.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.ActiveSession()->SaveToFile(columns, loglib::SaveScope::Columns);
        QCOMPARE(
            window.Opener()->Open({columns}, SessionOpener::Mode::AddToTab),
            SessionOpener::Outcome::AppliedConfiguration
        );
        QCOMPARE(window.ActiveSession()->Model()->rowCount(), 5);
        QVERIFY(loglib::HasLocators(window.ActiveSession()->Source().Descriptor()));
        QVERIFY(window.windowTitle().contains(QStringLiteral("log.jsonl")));
    }

    /** Filters are not part of a configuration, so writing one must not make the tab look saved. */
    static void TestSavingColumnsLeavesFiltersUnsaved()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        TestWindow window;
        LoadFileIntoActiveTab(window, WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        LogSession *session = window.ActiveSession();
        window.ActiveSession()->Filters().Set(
            "range", {.condition = {.columnKeys = {"n"}, .test = loglib::NumberCondition{.min = 1.0, .max = 2.0}}}
        );
        QVERIFY(session->HasUnsavedChanges());

        window.ActiveSession()->SaveToFile(dir.filePath(QStringLiteral("columns.json")), loglib::SaveScope::Columns);
        QVERIFY(session->HasUnsavedChanges());
        window.ActiveSession()->SaveToFile(dir.filePath(QStringLiteral("session.json")), loglib::SaveScope::Full);
        QVERIFY(!session->HasUnsavedChanges());
    }

    /** The first line of a tail is not the first line of its file, so an anchor would come back on another line. */
    static void TestLiveTailAnchorsAreNotSaved()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString path = dir.filePath(QStringLiteral("session.json"));

        TestWindow window;
        window.ActiveSession()->Loader()->OpenLiveTail(log);
        LogSession *session = window.ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        const std::optional<AnchorManager::Key> key = session->Model()->Anchors().KeyOf(2);
        QVERIFY(key.has_value());
        session->Anchors()->SetAnchor(*key, 0);

        window.ActiveSession()->SaveToFile(path, loglib::SaveScope::Full);
        const loglib::LogConfiguration saved = loglib::LoadConfiguration(logapp::QStringToFsPath(path));
        QVERIFY(loglib::HasLocators(saved.source));
        QVERIFY(saved.view.anchors.empty());
        // The anchor stays while the tail is open.
        QCOMPARE(session->Anchors()->Count(), std::size_t{1});

        // Opening the saved session leaves the tail alone.
        QCOMPARE(window.Opener()->Open({path}, SessionOpener::Mode::AddToTab), SessionOpener::Outcome::OpenedSession);
        QCOMPARE(window.Tabs()->count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(1)->Model()->rowCount(), 5, 60000);
    }
};

QTEST_MAIN(SessionArchiveWindowTest)
#include "session_archive_window_test.moc"
