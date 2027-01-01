#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/highlight_rules_controller.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/highlight_rules_editor.hpp"
#include "dialogs/network_stream_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "fake_source.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_description.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "session_tabs_helpers.hpp"
#include "settings/app_settings.hpp"
#include "settings/shortcut_catalog.hpp"
#include "tabs/session_archive.hpp"
#include "tabs/session_opener.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "theme/theme_control.hpp"
#include "views/column_view.hpp"
#include "views/find_bar.hpp"
#include "views/goto_navigator.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/progress_strip.hpp"
#include "window/main_window.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>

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

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionLoaderWindowTest : public QObject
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

    // Every tab opens its own files, so a cancel in one tab must not stop the other one.

    static void TestCancelInOneTabDoesNotStopTheOther()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString first = WriteGzipJsonl(temp.filePath(QStringLiteral("a.jsonl.gz")), 2000);
        const QString second = WriteGzipJsonl(temp.filePath(QStringLiteral("b.jsonl.gz")), 2000);

        TestWindow window;
        window.Opener()->Open({first}, SessionOpener::Mode::AddToTab);
        window.Tabs()->AddTab();
        window.Opener()->Open({second}, SessionOpener::Mode::AddToTab);
        const LogSession *sessionA = window.Tabs()->SessionAt(0);
        const LogSession *sessionB = window.Tabs()->SessionAt(1);
        QCOMPARE(sessionA->Loader()->OpeningPath(), first);
        QCOMPARE(sessionB->Loader()->OpeningPath(), second);

        sessionA->Loader()->RequestStop();
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
        QTRY_COMPARE_WITH_TIMEOUT(sessionB->Model()->rowCount(), 2000, 60000);
        QCOMPARE(sessionA->Model()->rowCount(), 0);
        QVERIFY(!sessionA->Source().IsActive());
    }

    // A static tab beside a live-tail tab has independent mode,
    // source-waiting latch, streaming display
    // label, and rotation-follow preference. A change on one tab must not project into the
    // sibling.

    static void TestPausingALiveTailUpdatesTheTabLabel()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("live.jsonl")), 5);
        QVERIFY(!path.isEmpty());

        TestWindow window;
        LogModel *model = window.ActiveSession() != nullptr ? window.ActiveSession()->Model() : nullptr;
        QVERIFY(model != nullptr);
        if (model == nullptr)
        {
            return;
        }
        window.ActiveSession()->Loader()->OpenLiveTail(path);
        QTRY_VERIFY_WITH_TIMEOUT(model->IsStreamingActive() && model->rowCount() == 5, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(window.Tabs()->tabText(0).contains(QStringLiteral("Live")), 60000);
        QVERIFY2(!window.ActiveSession()->HasUnsavedChanges(), "opening a stream is not an unsaved change");

        auto *pauseStream = window.findChild<QAction *>(QStringLiteral("actionPauseStream"));
        QVERIFY(pauseStream != nullptr && pauseStream->isEnabled());
        if (pauseStream == nullptr)
        {
            return;
        }
        pauseStream->setChecked(true);
        QVERIFY(window.Tabs()->tabText(0).contains(QStringLiteral("Paused")));

        pauseStream->setChecked(false);
        QVERIFY(window.Tabs()->tabText(0).contains(QStringLiteral("Live")));

        // Stopping while paused ends the pause too.
        pauseStream->setChecked(true);
        auto *stopStream = window.findChild<QAction *>(QStringLiteral("actionStopStream"));
        QVERIFY(stopStream != nullptr);
        if (stopStream == nullptr)
        {
            return;
        }
        stopStream->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!model->IsStreamingActive(), 60000);
        QCoreApplication::processEvents();
        QVERIFY(!window.Tabs()->tabText(0).contains(QStringLiteral("Paused")));
        QVERIFY(!window.Tabs()->tabText(0).contains(QStringLiteral("Live")));
        QCOMPARE(model->rowCount(), 5);
    }

    static void TestStaticAndLiveTailTabsHaveIndependentModeAndLabel()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *staticSession = window.Tabs()->SessionAt(0);
        LogSession *liveSession = window.Tabs()->SessionAt(1);
        QVERIFY(staticSession != nullptr);
        QVERIFY(liveSession != nullptr);
        if (staticSession == nullptr || liveSession == nullptr)
        {
            return;
        }

        // Both sessions start Idle with an empty streaming label.
        QVERIFY(!staticSession->Source().IsActive());
        QVERIFY(!liveSession->Source().IsActive());
        QVERIFY(staticSession->Source().Name().isEmpty());
        QVERIFY(liveSession->Source().Name().isEmpty());

        FakeSource(*staticSession).StartFile(loglib::SourceDescriptor(), QStringLiteral("static.log"));
        FakeSource(*liveSession).StartStream(QStringLiteral("live.log"));

        QCOMPARE(staticSession->Source().State(), SourceState::Loading);
        QCOMPARE(liveSession->Source().State(), SourceState::Live);
        QCOMPARE(staticSession->Source().Name(), QStringLiteral("static.log"));
        QCOMPARE(liveSession->Source().Name(), QStringLiteral("live.log"));
        QVERIFY(!staticSession->Source().IsLive());
        QVERIFY(liveSession->Source().IsLive());
    }

    static void TestSourceWaitingLatchIsPerTab()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }

        QVERIFY(!sessionA->Source().IsWaiting());
        QVERIFY(!sessionB->Source().IsWaiting());

        FakeSource(*sessionA).SetWaiting(true);
        QVERIFY(sessionA->Source().IsWaiting());
        QVERIFY2(!sessionB->Source().IsWaiting(), "Waiting on tab A must not project onto tab B.");

        FakeSource(*sessionA).SetWaiting(false);
        FakeSource(*sessionB).SetWaiting(true);
        QVERIFY(!sessionA->Source().IsWaiting());
        QVERIFY(sessionB->Source().IsWaiting());
    }

    static void TestTwoLiveTailTabsHaveIndependentIngestState()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *tailA = window.Tabs()->SessionAt(0);
        LogSession *tailB = window.Tabs()->SessionAt(1);
        QVERIFY(tailA != nullptr);
        QVERIFY(tailB != nullptr);
        if (tailA == nullptr || tailB == nullptr)
        {
            return;
        }

        FakeSource(*tailA).StartStream(QStringLiteral("/var/log/a.log"));
        FakeSource(*tailB).StartStream(QStringLiteral("/var/log/b.log"));

        // Distinct rotation-history preferences per session.
        loglib::SourceDescriptor srcA;
        srcA.kind = loglib::SourceDescriptor::Kind::File;
        srcA.locators = {{.path = std::string{"/var/log/a.log"}, .key = std::string{"/var/log/a.log"}}};
        srcA.followRotationSiblings = true;
        FakeSource(*tailA).Describe(srcA);

        loglib::SourceDescriptor srcB;
        srcB.kind = loglib::SourceDescriptor::Kind::File;
        srcB.locators = {{.path = std::string{"/var/log/b.log"}, .key = std::string{"/var/log/b.log"}}};
        srcB.followRotationSiblings = false;
        FakeSource(*tailB).Describe(srcB);

        QVERIFY(tailA->Source().Descriptor().has_value());
        QVERIFY(tailB->Source().Descriptor().has_value());
        QVERIFY(tailA->Source().Descriptor()->followRotationSiblings);
        QVERIFY(!tailB->Source().Descriptor()->followRotationSiblings);
    }

    // Background streaming completion settles the
    // origin tab (mode -> Idle, SourceWaiting -> false, chrome
    // refresh) even when the user has switched to a different
    // tab.

    static void TestBackgroundStreamingFinishedSettlesOriginMode()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        QCOMPARE(window.Tabs()->count(), 2);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }
        // Sanity: after activating the new tab, B is the active
        // session and A is the background one.
        QCOMPARE(window.ActiveSession(), sessionB);

        // Simulate Session A having an in-flight parse.
        FakeSource(*sessionA).StartOpening();
        FakeSource(*sessionA).SetWaiting(true);
        QCOMPARE(sessionA->Source().State(), SourceState::Loading);
        QVERIFY(sessionA->Source().IsWaiting());

        // Emit the model's streaming-finished signal for the
        // BACKGROUND session. The persistent per-tab connection
        // installed by `InstallPerTabPersistentConnections`
        // routes this into `HandleStreamingFinishedFor(sessionA,
        // Success)` even though `mSession == sessionB`.
        LogModel *modelA = sessionA->Model();
        QVERIFY(modelA != nullptr);
        emit modelA->streamingFinished(StreamingResult::Success);

        // Origin settled.
        QVERIFY(!sessionA->Source().IsActive());
        QVERIFY(!sessionA->Source().IsWaiting());
        // Sibling was not disturbed.
        QVERIFY(!sessionB->Source().IsActive());
        QVERIFY(!sessionB->Source().IsWaiting());
    }

    static void TestBackgroundTabLoadsAllItsFiles()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString first = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 5);
        const QString second = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 7);

        TestWindow window;
        window.Opener()->Open({first, second}, SessionOpener::Mode::AddToTab);
        window.Tabs()->AddTab();
        const LogSession *sessionA = window.Tabs()->SessionAt(0);
        const LogSession *sessionB = window.Tabs()->SessionAt(1);
        QCOMPARE(window.ActiveSession(), sessionB);

        QTRY_COMPARE_WITH_TIMEOUT(sessionA->Model()->rowCount(), 12, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Source().IsActive(), 60000);
        QCOMPARE(window.ActiveSession(), sessionB);
        QCOMPARE(sessionB->Model()->rowCount(), 0);
        QVERIFY(!sessionB->Source().IsActive());
    }

    // Closing a tab with a queued follow-up file must not start that file
    // and must not mutate the surviving session or view.

    static void TestClosingTabDoesNotStartQueuedFileOrMutateSurvivor()
    {
        const QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString first = WriteGzipJsonl(temp.filePath(QStringLiteral("a.jsonl.gz")), 2000);
        const QString second = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 7);

        TestWindow window;
        window.Opener()->Open({first, second}, SessionOpener::Mode::AddToTab);
        window.Tabs()->AddTab();
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        const LogSessionView *viewB = window.Tabs()->ViewAt(1);
        const bool viewBEnabled = viewB->IsContentEnabled();
        QCOMPARE(sessionA->Loader()->WaitingFiles(), QStringList({first, second}));
        const QSignalSpy started(sessionA->Loader(), &SessionLoader::loadingStarted);

        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.Tabs()->IndexOf(sessionA), -1);
        QCOMPARE(window.ActiveSession(), sessionB);
        QVERIFY(!sessionA->Loader()->IsOpeningFile());
        QVERIFY(sessionA->Loader()->WaitingFiles().isEmpty());

        QCoreApplication::processEvents();
        QCOMPARE(started.count(), 0);
        QVERIFY(!sessionB->Source().IsActive());
        QCOMPARE(sessionB->Model()->rowCount(), 0);
        QCOMPARE(viewB->IsContentEnabled(), viewBEnabled);
    }

    // Autosave walks hosted sessions in place. It must not activate
    // tabs or rebind shared docks.

    static void TestTabSwitchPreservesSessionRowsFiltersAndSources()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 200);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 300);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        AddContainsFilter(window, QStringLiteral("1"));

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr && sessionA->Model() != nullptr && sessionA->FilterProxy() != nullptr);
        const int rowsA = sessionA->Model()->rowCount();
        const int filteredA = sessionA->FilterProxy()->rowCount();
        QVERIFY(sessionA->Source().Descriptor().has_value());
        const auto locatorsA = sessionA->Source().Descriptor()->locators;
        QVERIFY(!sessionA->Filters().ById().empty());
        QVERIFY(filteredA < rowsA);

        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        AddContainsFilter(window, QStringLiteral("2"));

        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionB != nullptr && sessionB->Model() != nullptr && sessionB->FilterProxy() != nullptr);
        const int rowsB = sessionB->Model()->rowCount();
        const int filteredB = sessionB->FilterProxy()->rowCount();
        QVERIFY(sessionB->Source().Descriptor().has_value());
        const auto locatorsB = sessionB->Source().Descriptor()->locators;
        QVERIFY(!sessionB->Filters().ById().empty());
        QVERIFY(filteredB < rowsB);

        QSignalSpy resetA(sessionA->Model(), &QAbstractItemModel::modelReset);
        QSignalSpy resetB(sessionB->Model(), &QAbstractItemModel::modelReset);
        QSignalSpy streamA(sessionA->Model(), &LogModel::streamingFinished);
        QSignalSpy streamB(sessionB->Model(), &LogModel::streamingFinished);
        QSignalSpy layoutA(sessionA->FilterProxy(), &QAbstractItemModel::layoutAboutToBeChanged);
        QSignalSpy layoutB(sessionB->FilterProxy(), &QAbstractItemModel::layoutAboutToBeChanged);

        window.Tabs()->setCurrentIndex(0);
        window.Tabs()->setCurrentIndex(1);
        window.Tabs()->setCurrentIndex(0);

        QCOMPARE(resetA.count(), 0);
        QCOMPARE(resetB.count(), 0);
        QCOMPARE(streamA.count(), 0);
        QCOMPARE(streamB.count(), 0);
        QCOMPARE(layoutA.count(), 0);
        QCOMPARE(layoutB.count(), 0);
        QCOMPARE(sessionA->Model()->rowCount(), rowsA);
        QCOMPARE(sessionB->Model()->rowCount(), rowsB);
        QCOMPARE(sessionA->FilterProxy()->rowCount(), filteredA);
        QCOMPARE(sessionB->FilterProxy()->rowCount(), filteredB);
        QCOMPARE(sessionA->Source().Descriptor()->locators, locatorsA);
        QCOMPARE(sessionB->Source().Descriptor()->locators, locatorsB);
    }

    static void TestTabSwitchDefersHiddenHistogramRebuild()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("hist-a.jsonl")), 80);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("hist-b.jsonl")), 90);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);

        auto *histogram = window.findChild<HistogramDock *>();
        QVERIFY(histogram != nullptr && histogram->Model() != nullptr);
        histogram->hide();
        QVERIFY(!histogram->isVisible());

        QSignalSpy bucketsChanged(histogram->Model(), &HistogramModel::bucketsChanged);
        window.Tabs()->setCurrentIndex(0);
        QVERIFY(histogram->Model()->IsDeferredBindPending());
        QCOMPARE(bucketsChanged.count(), 0);

        window.Tabs()->setCurrentIndex(1);
        QVERIFY(histogram->Model()->IsDeferredBindPending());
        QCOMPARE(bucketsChanged.count(), 0);
        QCOMPARE(histogram->BoundSession(), window.Tabs()->SessionAt(1));
    }

    static void TestDecompressingTabKeepsOwnershipAfterSwitch()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteGzipJsonl(temp.filePath(QStringLiteral("a.jsonl.gz")), 8000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        window.Opener()->Open({pathA});
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionA->Loader()->IsOpeningFile());
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        QVERIFY(viewA != nullptr);
        QVERIFY(!viewA->IsContentEnabled());

        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.Tabs()->widget(1));
        QVERIFY(sessionB != nullptr && viewB != nullptr);
        QCOMPARE(window.ActiveSession(), sessionB);
        QVERIFY(viewB->IsContentEnabled());
        if (sessionA->Loader()->IsOpeningFile())
        {
            QVERIFY(!viewA->IsContentEnabled());
            QVERIFY(!viewA->Progress().isHidden());
        }

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile(), 60000);
        QVERIFY(viewA->IsContentEnabled());
        QVERIFY(viewB->IsContentEnabled());
    }

    static void TestNewSessionCancelsDecompressionBeforeModelReset()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString path = WriteGzipJsonl(temp.filePath(QStringLiteral("in-flight.jsonl.gz")), 12000);
        QVERIFY(!path.isEmpty());

        TestWindow window;
        window.Opener()->Open({path});
        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        QVERIFY(session->Loader()->IsOpeningFile());

        window.Trigger("actionNewSession");
        QVERIFY(!session->Loader()->IsOpeningFile());
        QVERIFY(session->Model() != nullptr);
        QCOMPARE(session->Model()->rowCount(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!session->Loader()->IsOpeningFile(), 60000);
        QCOMPARE(session->Model()->rowCount(), 0);
    }

    static void TestConcurrentDecompressionLocksOnlyOwnViews()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteGzipJsonl(temp.filePath(QStringLiteral("a.jsonl.gz")), 12000);
        const QString pathB = WriteGzipJsonl(temp.filePath(QStringLiteral("b.jsonl.gz")), 12000);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        window.Opener()->Open({pathA});
        window.Tabs()->AddTab();
        window.Opener()->Open({pathB});

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        LogSessionView *viewB = qobject_cast<LogSessionView *>(window.Tabs()->widget(1));
        QVERIFY(viewA != nullptr && viewB != nullptr);

        QVERIFY(sessionA->Loader()->IsOpeningFile() || sessionB->Loader()->IsOpeningFile());
        if (sessionA->Loader()->IsOpeningFile())
        {
            QVERIFY(!viewA->IsContentEnabled());
        }
        if (sessionB->Loader()->IsOpeningFile())
        {
            QVERIFY(!viewB->IsContentEnabled());
        }

        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Loader()->IsOpeningFile() && !sessionB->Loader()->IsOpeningFile(), 60000);
        QVERIFY(viewA->IsContentEnabled());
        QVERIFY(viewB->IsContentEnabled());
    }

    static void TestConcurrentStreamCompletionAcrossTabs()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("a.jsonl")), 20000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("b.jsonl")), 20000);
        QVERIFY(!pathA.isEmpty());
        QVERIFY(!pathB.isEmpty());

        TestWindow window;
        window.Opener()->Open({pathA});
        window.Tabs()->AddTab();
        window.Opener()->Open({pathB});

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        LogModel *modelA = sessionA->Model();
        LogModel *modelB = sessionB->Model();
        QVERIFY(modelA != nullptr && modelB != nullptr);

        QTRY_VERIFY_WITH_TIMEOUT(modelA->rowCount() > 0 && modelB->rowCount() > 0, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!modelA->IsStreamingActive() && !modelB->IsStreamingActive(), 60000);
        QCOMPARE(window.ActiveSession(), sessionB);
    }

    static void TestUnselectedTabProgressCancelStaysAuthoritative()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("export-a.jsonl")), 4000);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("export-b.jsonl")), 8);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, pathB);

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSessionView *viewA = qobject_cast<LogSessionView *>(window.Tabs()->widget(0));
        QVERIFY(sessionA != nullptr && viewA != nullptr);

        window.Tabs()->setCurrentIndex(0);
        ExportBundle(*window.ActiveSession(), temp.filePath(QStringLiteral("cancel-a.slvbundle")));
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(!viewA->Progress().isHidden());
        QVERIFY(viewA->Progress().CancelButton()->isEnabled());

        window.Tabs()->setCurrentIndex(1);
        QVERIFY(sessionA->Exporter()->IsRunning());
        QVERIFY(!viewA->Progress().isHidden());
        QVERIFY(viewA->Progress().CancelButton()->isEnabled());
        viewA->Progress().CancelButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(!sessionA->Exporter()->IsRunning(), 60000);
        QVERIFY(viewA->Progress().isHidden());
        QVERIFY(viewA->IsContentEnabled());
    }

    /** A tab that is still opening its first file is in use, although it has neither a source nor rows yet. */
    static void TestAStreamDoesNotTakeOverATabThatIsOpeningAFile()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("app.jsonl")), 5);

        TestWindow window;
        const LogSession *session = window.ActiveSession();
        window.Opener()->Open({path}, SessionOpener::Mode::AddToTab);
        window.Opener()->OpenNetworkStream(
            {.protocol = NetworkStreamDialog::Protocol::Udp, .bindAddress = QStringLiteral("127.0.0.1"), .port = 0},
            1024
        );
        QCOMPARE(window.Tabs()->count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
    }

    /** The zone of an IPv6 address follows a percent sign, which must not be taken for a placeholder. */
    static void TestAFailedListenerNamesItsAddress()
    {
        TestWindow window;
        window.Opener()->OpenNetworkStream(
            {
                .protocol = NetworkStreamDialog::Protocol::Udp,
                .bindAddress = QStringLiteral("no address%1"),
                .port = 5141,
            },
            1024
        );
        QCOMPARE(window.Tabs()->count(), 1);
        const auto *const label = window.ActiveView()->findChild<QLabel *>(QStringLiteral("openFailureLabel"));
        QVERIFY(label != nullptr);
        QVERIFY2(
            label->text().startsWith(QStringLiteral("Could not listen on no address%1:5141: ")),
            qPrintable(label->text())
        );
    }

    /** The live file still follows when one of its rotated files cannot be opened. */
    static void TestATailStartsAfterItsLastRotatedFileFailed()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("app.log")), 5);
        QVERIFY(!WriteJsonlFixture(dir.filePath(QStringLiteral("app.log.2")), 5).isEmpty());
        QFile unknown(dir.filePath(QStringLiteral("app.log.1")));
        QVERIFY(unknown.open(QIODevice::WriteOnly));
        unknown.write("no format matches this line\nand not this one either\n");
        unknown.close();

        TestWindow window;
        window.ActiveSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 10, 10000);
        QVERIFY(session->Source().IsLive());
    }

    /** A failed switch from the rotated files to the live file leaves a finished session, not one that seems busy. */
    static void TestFailedTailAfterRotatedFilesEndsTheSession()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("app.log")), 5);
        QVERIFY(!WriteJsonlFixture(dir.filePath(QStringLiteral("app.log.1")), 5).isEmpty());

        TestWindow window;
        const LogSession *session = window.ActiveSession();
        window.ActiveSession()->Loader()->OpenLiveTail(path);
        QCOMPARE(session->Loader()->WaitingFiles().size(), 2);
        // The rotated file is opened first, so the tail finds its file gone.
        QVERIFY(QFile::remove(path));
        QTRY_VERIFY_WITH_TIMEOUT(session->Loader()->WaitingFiles().isEmpty() && !session->Source().IsActive(), 60000);

        QCOMPARE(session->Model()->rowCount(), 5);
        QVERIFY(!session->Source().IsActive());
        QVERIFY(window.findChild<QAction *>(QStringLiteral("actionSaveConfiguration"))->isEnabled());
    }

    /** A tail that cannot be opened must not leave the state of the tail it replaced. */
    static void TestFailedTailDoesNotKeepTheOldStream()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 5);

        TestWindow window;
        window.ActiveSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);

        window.ActiveSession()->Loader()->OpenLiveTail(dir.filePath(QStringLiteral("missing.jsonl")));
        QVERIFY(!session->Model()->IsStreamingActive());
        QVERIFY(!session->Source().IsActive());
        QVERIFY(!session->Source().Descriptor().has_value());
        QVERIFY(window.findChild<QAction *>(QStringLiteral("actionSaveConfiguration"))->isEnabled());
    }

    static void TestBackgroundTailKeepsItsState()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 5);

        TestWindow window;
        window.ActiveSession()->Loader()->OpenLiveTail(path);
        LogSession *session = window.ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        window.Tabs()->AddTab();

        QVERIFY(AppendText(path, "{\"n\":5}\nnot json\n{\"n\":6}\n"));
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 7, 60000);
        QCOMPARE(session->StreamingLineCount(), qsizetype{7});
        QCOMPARE(session->StreamingErrorCount(), qsizetype{1});

        emit session->Model()->sourceStatusChanged(loglib::SourceStatus::Waiting);
        QVERIFY(session->Source().IsWaiting());
        QVERIFY(!window.ActiveSession()->Source().IsWaiting());
        emit session->Model()->sourceStatusChanged(loglib::SourceStatus::Running);
        QVERIFY(!session->Source().IsWaiting());
    }

    static void TestPauseAndFollowBelongToATab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString first = WriteJsonlFixture(dir.filePath(QStringLiteral("first.jsonl")), 5);
        const QString second = WriteJsonlFixture(dir.filePath(QStringLiteral("second.jsonl")), 5);

        TestWindow window;
        auto *pause = window.findChild<QAction *>(QStringLiteral("actionPauseStream"));
        auto *follow = window.findChild<QAction *>(QStringLiteral("actionFollowTail"));
        QVERIFY(pause != nullptr);
        QVERIFY(follow != nullptr);
        window.ActiveSession()->Loader()->OpenLiveTail(first);
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(0)->Model()->rowCount(), 5, 60000);
        window.Tabs()->AddTab();
        window.ActiveSession()->Loader()->OpenLiveTail(second);
        QTRY_COMPARE_WITH_TIMEOUT(window.Tabs()->SessionAt(1)->Model()->rowCount(), 5, 60000);

        pause->setChecked(true);
        follow->setChecked(false);
        QVERIFY(window.Tabs()->SessionAt(1)->Model()->Sink()->IsPaused());

        window.Tabs()->setCurrentIndex(0);
        QVERIFY(!window.Tabs()->SessionAt(0)->Model()->Sink()->IsPaused());
        QVERIFY2(!pause->isChecked(), "Pause must show the state of the tab that is shown");
        QVERIFY2(follow->isChecked(), "scrolling away in one tab must not stop following in another");
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->PendingNewRowsSuppressed());

        window.Tabs()->setCurrentIndex(1);
        QVERIFY(pause->isChecked());
        QVERIFY(!follow->isChecked());
        QVERIFY(!window.Tabs()->ViewAt(1)->TableView()->PendingNewRowsSuppressed());

        // One press must be enough to resume, whichever tab was shown before.
        pause->trigger();
        QVERIFY(!window.Tabs()->SessionAt(1)->Model()->Sink()->IsPaused());
    }

    static void TestRetentionDoesNotTrimFiles()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        constexpr int ROWS = 1200;
        const QString first = WriteJsonlFixture(dir.filePath(QStringLiteral("first.jsonl")), ROWS);
        const QString second = WriteJsonlFixture(dir.filePath(QStringLiteral("second.jsonl")), ROWS);
        TestWindow window;
        const LogSession *session = window.ActiveSession();
        LogModel *model = session->Model();

        // The model is reset right before the rows of the file arrive.
        bool changedWhileLoading = false;
        const QMetaObject::Connection onReset = connect(model, &LogModel::modelReset, &window, [&] {
            changedWhileLoading = session->Source().State() == SourceState::Loading;
            TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        });
        LoadFileIntoActiveTab(window, first);
        disconnect(onReset);
        QVERIFY(changedWhileLoading);
        QCOMPARE(model->rowCount(), ROWS);

        // The change also reaches the finished tab, and a file added to it later must stay complete.
        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES + 1);
        window.Opener()->Open({second}, SessionOpener::Mode::AddToTab);
        QTRY_VERIFY_WITH_TIMEOUT(!session->Source().IsActive() && model->rowCount() != ROWS, 60000);
        QCOMPARE(model->rowCount(), 2 * ROWS);
    }

    static void TestRetentionReachesATailThatStillLoadsItsHistory()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("app.log")), 5);
        QVERIFY(!WriteJsonlFixture(dir.filePath(QStringLiteral("app.log.1")), 5).isEmpty());

        TestWindow window;
        const LogSession *session = window.ActiveSession();
        window.ActiveSession()->Loader()->OpenLiveTail(path);
        QCOMPARE(session->Loader()->WaitingFiles().size(), 2);

        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        QTRY_VERIFY_WITH_TIMEOUT(session->Source().IsLive(), 60000);
        QCOMPARE(session->Model()->RetentionCap(), loglib::MIN_RETENTION_LINES);
    }

    static void TestAConfigurationWithLogsLeavesATailRunning()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString tail = WriteJsonlFixture(dir.filePath(QStringLiteral("tail.jsonl")), 5);
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 7);
        const QString configuration = dir.filePath(QStringLiteral("view.json"));

        TestWindow window;
        window.ActiveSession()->Loader()->OpenLiveTail(tail);
        LogSession *session = window.ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        window.ActiveSession()->SaveToFile(configuration, loglib::SaveScope::Full);
        AddContainsFilter(window, QStringLiteral("1"));

        // The log goes into a tab of its own, so there is nothing to ask and the tail goes on.
        QCOMPARE(window.Opener()->Open({configuration, log}), SessionOpener::Outcome::AppliedConfigurationToLogs);
        QVERIFY(TestPrompts().Questions().isEmpty());
        QCOMPARE(window.Tabs()->count(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(window.ActiveSession()->Model()->rowCount(), 7, 60000);
        QVERIFY(session->Source().IsLive());
        QCOMPARE(session->Model()->rowCount(), 5);
        QCOMPARE(session->Filters().ById().size(), std::size_t{1});
    }

    static void TestDroppedConfigurationAppliesItsHighlights()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 10);
        const QString configuration = dir.filePath(QStringLiteral("rules.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        LogSession *session = window.ActiveSession();
        loglib::HighlightRule rule = MakeHighlightRule();
        rule.condition.test = loglib::NumberCondition{.min = 3.0, .max = 3.0};
        loglib::HighlightRule inactive = rule;
        inactive.condition.columnKeys = {"missing"};
        session->SetHighlightRules({rule, inactive});
        session->ApplyPendingHighlightRules();
        window.ActiveSession()->SaveToFile(configuration, loglib::SaveScope::Full);
        session->SetHighlightRules({});
        session->ApplyPendingHighlightRules();
        QVERIFY(session->Highlights()->Rules().empty());
        window.findChild<HighlightRulesController *>()->Open();
        HighlightRulesEditor *editor = window.findChild<HighlightRulesEditor *>();
        QVERIFY(editor != nullptr);
        QVERIFY(editor->Rules().empty());

        QCOMPARE(
            window.Opener()->Open({configuration}, SessionOpener::Mode::AddToTab),
            SessionOpener::Outcome::AppliedConfiguration
        );
        QCOMPARE(session->Highlights()->Rules().size(), std::size_t{2});
        QCOMPARE(session->Highlights()->InactiveCount(), std::size_t{1});
        QVERIFY(session->Highlights()->LastMatchFor(3).has_value());
        QVERIFY(!session->Highlights()->LastMatchFor(4).has_value());
        QVERIFY2(editor->Rules().size() == 2, "the open editor must show the loaded rules");
    }

    /** The parser of a running stream was set up for the current columns, so they cannot be replaced under it. */
    static void TestDroppedConfigurationIsRefusedDuringAStream()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);
        const QString configuration = dir.filePath(QStringLiteral("columns.json"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.ActiveSession()->SaveToFile(configuration, loglib::SaveScope::Columns);
        window.Trigger("actionNewSession");
        window.ActiveSession()->Loader()->OpenLiveTail(log);
        LogSession *session = window.ActiveSession();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 5, 60000);
        const QSignalSpy resets(session->Model(), &QAbstractItemModel::modelReset);

        QCOMPARE(
            window.Opener()->Open({configuration}, SessionOpener::Mode::AddToTab),
            SessionOpener::Outcome::RejectedWhileReading
        );
        QCOMPARE(resets.count(), 0);
        QVERIFY(session->Source().Descriptor().has_value());
        QVERIFY(session->Source().IsActive());
    }

    /** The choice to leave rotated files out belongs to the tab that opens the file, not to the tab that is shown. */
    static void TestRotationChoiceOfTheOpeningTabIsKept()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5);

        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *session = window.ActiveSession();
        const QSignalSpy finished(session->Model(), &LogModel::streamingFinished);
        window.Opener()->Open({path}, SessionOpener::Mode::NewTab, SessionLoader::RotatedHistory::Off);
        window.Tabs()->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QVERIFY(session->Source().Descriptor().has_value());
        QVERIFY(!session->Source().Descriptor()->followRotationSiblings);
    }

    static void TestColumnsFitTheContentOfABackgroundTab()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(path, "{\"a\":\"" + QByteArray(60, 'w') + "\",\"b\":1}\n"));

        TestWindow shown;
        LoadFileIntoActiveTab(shown, path);
        const int expected = shown.Tabs()->ViewAt(0)->TableView()->columnWidth(0);

        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        const LogSession *session = window.ActiveSession();
        const QSignalSpy finished(session->Model(), &LogModel::streamingFinished);
        window.Opener()->Open({path});
        window.Tabs()->setCurrentIndex(1);
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QCOMPARE(window.Tabs()->ViewAt(0)->TableView()->columnWidth(0), expected);
    }

    static void TestFileWithoutLogLinesIsReported()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString empty = dir.filePath(QStringLiteral("empty.log"));
        QVERIFY(AppendText(empty, {}));
        TestWindow window;
        const QSignalSpy finished(window.ActiveSession()->Model(), &LogModel::streamingFinished);
        const auto open = [&window, &finished](const QString &path) {
            window.statusBar()->clearMessage();
            const qsizetype before = finished.count();
            window.Opener()->Open({path}, SessionOpener::Mode::AddToTab);
            QTRY_VERIFY_WITH_TIMEOUT(finished.count() > before, 60000);
        };

        open(empty);
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("empty.log")));
        open(WriteJsonlFixture(dir.filePath(QStringLiteral("log.jsonl")), 5));
        QCOMPARE(window.ActiveSession()->Model()->rowCount(), 5);
        QVERIFY(!window.statusBar()->currentMessage().contains(QStringLiteral("no log lines")));
        // The rows that are already loaded must not hide that this file added none.
        const QString second = dir.filePath(QStringLiteral("second.log"));
        QVERIFY(AppendText(second, {}));
        open(second);
        QCOMPARE(window.ActiveSession()->Model()->rowCount(), 5);
        QVERIFY(window.statusBar()->currentMessage().contains(QStringLiteral("second.log")));
    }
};

QTEST_MAIN(SessionLoaderWindowTest)
#include "session_loader_window_test.moc"
