#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "commands/highlight_rules_controller.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "dialogs/highlight_rules_editor.hpp"
#include "dialogs/network_stream_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "fake_source.hpp"
#include "models/histogram_model.hpp"
#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"
#include "session/session_description.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/session_store.hpp"
#include "session_edits.hpp"
#include "session_tabs_helpers.hpp"
#include "settings/app_settings.hpp"
#include "settings/shortcut_catalog.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"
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
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_zone_context.hpp>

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

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionTabsWindowTest : public QObject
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

    // Active-session accessors return the constructed pair.

    static void TestActiveSessionAccessorReturnsConstructedSession()
    {
        const TestWindow window;
        QVERIFY(window.ActiveSession() != nullptr);
    }

    static void TestActiveSessionViewAccessorReturnsConstructedView()
    {
        const TestWindow window;
        QVERIFY(window.ActiveView() != nullptr);
        QCOMPARE(window.ActiveView()->Session(), window.ActiveSession());
    }

    // `hostedSessions()` is the collection every
    // window-wide operation (modified aggregation, close preflight,
    // and preference broadcast) walks.

    static void TestHostedSessionsContainsExactlyTheActiveSession()
    {
        const TestWindow window;
        const std::vector<LogSession *> sessions = window.Tabs()->Sessions();
        QCOMPARE(sessions.size(), static_cast<std::size_t>(1));
        QCOMPARE(sessions.front(), window.ActiveSession());
    }

    // Modified-window aggregation folds every hosted
    // session's dirty marker. Single-session windows resolve to the
    // active session's `HasUnsavedChanges()`.

    static void TestAggregateWindowModifiedFollowsActiveSessionDirty()
    {
        // Non-`const` because the test observably mutates
        // `window` state via `setWindowModified` through the
        // signal fan, even though the mutation ROUTE goes through
        // `ActiveSession()->MarkFiltersDirty()`. Marking `window`
        // const would satisfy `misc-const-correctness` (since
        // `ActiveSession()` is a const method returning a non-
        // const pointer) but would lie about the test's intent.
        TestWindow window; // NOLINT(misc-const-correctness)
        QVERIFY(!window.isWindowModified());

        // Mark dirty on the active session; the ctor-installed
        // `filtersDirtyChanged` connection fans through
        // `AggregateWindowModified` -> `setWindowModified(true)`.
        MakeUnsavedChange(*window.ActiveSession());
        QVERIFY(window.isWindowModified());

        // Clear it and reverse-verify.
        window.ActiveSession()->ClearFiltersDirty();
        QVERIFY(!window.isWindowModified());
    }

    /** A file that is dropped on the tab later has to follow the new preference. */
    static void TestRotationHistoryPreferenceMirrorsIntoSource()
    {
        TestWindow window;
        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);

        loglib::SourceDescriptor source;
        source.kind = loglib::SourceDescriptor::Kind::File;
        source.locators = {{.path = "/tmp/example.log", .key = "/tmp/example.log"}};
        source.followRotationSiblings = true;
        FakeSource(*session).Describe(source);

        TestSettings().SetAutoDetectRotatedHistory(false);

        const auto &effective = session->Source().Descriptor();
        QVERIFY(effective.has_value());
        QVERIFY(!effective->followRotationSiblings);
    }

    // The window title is projected from the active
    // session's streaming file name / source descriptor. Empty
    // session -> app-name-only title; assigning a file name and
    // firing a presentation refresh (via `filtersDirtyChanged` -->
    // shell `UpdateWindowTitle` connection) lifts it into the title.
    // Not asserting the exact separator glyphs (they are u2014 EM
    // DASH etc.) -- only the source-label substring is invariant.

    static void TestWindowTitleProjectsFromActiveSessionSourceLabel()
    {
        // Non-`const` because the test drives
        // `UpdateWindowTitle` via the ctor-installed signal fan
        // triggered by `MarkFiltersDirty`, which observably
        // mutates `windowTitle()` on `window`. See the identical
        // rationale on
        // `TestAggregateWindowModifiedFollowsActiveSessionDirty`
        // above.
        TestWindow window; // NOLINT(misc-const-correctness)
        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);

        const QString appName = QStringLiteral("Structured Log Viewer");
        // Empty session: title starts with the app name (Qt appends
        // "[*]" at the end for the modified-marker placeholder).
        QVERIFY(window.windowTitle().contains(appName));

        // Populate the session's streaming file name, then drive
        // `UpdateWindowTitle` via the ctor-installed
        // `filtersDirtyChanged` connection (session bump ->
        // aggregator + title refresh). `MarkFiltersDirty` / then
        // `ClearFiltersDirty` restores the modified marker so the
        // pin does not leak dirt into subsequent tests within the
        // same process.
        FakeSource(*session).StartStream(QStringLiteral("dummy.log"));
        MakeUnsavedChange(*session);
        QVERIFY(window.windowTitle().contains(QStringLiteral("dummy.log")));
        session->ClearFiltersDirty();
    }

    // Tab creation, activation, closure, and shortcut behavior.

    static void TestNewWindowHasOneUntitledTab()
    {
        const TestWindow window;
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QVERIFY(window.Tabs() != nullptr);
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("Untitled"));
        QCOMPARE(window.Tabs()->SessionAt(0), window.ActiveSession());
        QCOMPARE(window.Tabs()->ViewAt(0), window.ActiveView());
    }

    static void TestTabStripIsHiddenWhileTheOnlyTabIsBlank()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        window.show();
        const QTabBar *bar = window.Tabs()->tabBar();
        QVERIFY(!bar->isVisible());
        // The page takes over the space of the hidden strip.
        QTRY_COMPARE(window.Tabs()->ViewAt(0)->mapTo(window.Tabs(), QPoint(0, 0)).y(), 0);

        window.Tabs()->AddTab();
        QVERIFY(bar->isVisible());
        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        QVERIFY(!bar->isVisible());

        MakeUnsavedChange(*window.ActiveSession());
        QVERIFY(bar->isVisible());
        window.ActiveSession()->ClearFiltersDirty();
        QVERIFY(!bar->isVisible());

        LoadFileIntoActiveTab(window, path);
        QVERIFY(bar->isVisible());
        window.Trigger("actionNewSession");
        QTRY_VERIFY(!bar->isVisible());
    }

    static void TestRenamingABlankTabShowsTheTabStrip()
    {
        TestWindow window;
        window.show();
        const QTabBar *bar = window.Tabs()->tabBar();
        QVERIFY(!bar->isVisible());

        window.Tabs()->StartRename(0);
        QVERIFY(bar->isVisible());
        QPointer<QLineEdit> editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        QVERIFY(editor->isVisible());
        QCOMPARE(editor->geometry(), bar->tabRect(0));
        QVERIFY(bar->rect().contains(editor->geometry()));
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(editor, &escape);
        QVERIFY(!bar->isVisible());
        QTRY_VERIFY(editor.isNull());

        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QStringLiteral("Incident 42"));
        QVERIFY(bar->isVisible());
        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QString{});
        QVERIFY(!bar->isVisible());
    }

    static void TestFilterThatHidesEveryRowDoesNotShowStartPage()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        const LogTableView *table = window.Tabs()->ViewAt(0)->TableView();

        auto expression = loglib::ParseQuery("n in [100..200]", loglib::TimeZoneContext{});
        QVERIFY(expression.has_value());
        window.ActiveSession()->Filters().SetExpression(std::move(*expression));
        QTRY_COMPARE(table->model()->rowCount(), 0);
        QCOMPARE(window.ActiveSession()->Model()->rowCount(), 3);
        QVERIFY(!table->ShowsStartPage());
    }

    /** A network tab is restored without its stream, so it has a name but nothing to show. */
    static void TestRestoredNetworkTabShowsStripAndStartPage()
    {
        SavedWindow snapshot;
        snapshot.tabs = {{.session = {}, .title = QStringLiteral("tcp://127.0.0.1:9000"), .customTitle = {}}};

        TestWindow window;
        QVERIFY(window.RestoreWindow(snapshot).isEmpty());
        window.show();
        const QTabBar *bar = window.Tabs()->tabBar();
        QVERIFY(bar->isVisible());
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage());

        window.CloseTab(0);
        QVERIFY(!bar->isVisible());
    }

    static void TestAddNewTabAppendsAndActivatesByDefault()
    {
        TestWindow window;
        const LogSession *originalSession = window.ActiveSession();
        QVERIFY(originalSession != nullptr);

        const SessionInstanceId newId = window.Tabs()->AddTab()->InstanceId();
        QVERIFY(newId.isValid());
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 1);

        // Alias re-point ran through `OnActiveTabChanged`.
        QVERIFY(window.ActiveSession() != nullptr);
        QVERIFY(window.ActiveSession() != originalSession);
        QCOMPARE(window.ActiveSession()->InstanceId(), newId);
    }

    // Every tab's table gets the same style, not only the first one.
    static void TestNewTabTableHasTheSameStyleAsTheFirst()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        const LogTableView *first = window.Tabs()->ViewAt(0)->TableView();
        const LogTableView *second = window.Tabs()->ViewAt(1)->TableView();
        QVERIFY(first != nullptr);
        QVERIFY(second != nullptr);
        QVERIFY(!first->horizontalHeader()->styleSheet().isEmpty());
        QCOMPARE(second->horizontalHeader()->styleSheet(), first->horizontalHeader()->styleSheet());
        QCOMPARE(second->styleSheet(), first->styleSheet());
    }

    /** Each tab keeps the filter icon that it drew last, so it has to notice a new color, also in the background. */
    static void TestPaletteChangeReachesHeaderIconsOfBackgroundTabs()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        window.Tabs()->AddTab();
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        LogModel *background = window.Tabs()->SessionAt(0)->Model();
        QVERIFY(background != window.ActiveSession()->Model());
        background->SetColumnFilterDetails({QStringList{QStringLiteral("filtered")}});

        const QPalette original = QApplication::palette();
        const QScopeGuard restore([&original] { QApplication::setPalette(original); });
        const auto icon = [background] {
            return background->headerData(0, Qt::Horizontal, Qt::DecorationRole).value<QIcon>().pixmap(16).toImage();
        };
        const QImage before = icon();
        QVERIFY(!before.isNull());
        QPalette palette = original;
        palette.setColor(QPalette::WindowText, QColor(255, 0, 0));
        QApplication::setPalette(palette);
        QCoreApplication::processEvents();
        QVERIFY(icon() != before);
    }

    static void TestAddNewTabInBackgroundKeepsActiveTab()
    {
        TestWindow window;
        LogSession *originalSession = window.ActiveSession();
        QVERIFY(originalSession != nullptr);

        const SessionInstanceId newId = window.Tabs()->AddTab(/*select=*/false)->InstanceId();
        QVERIFY(newId.isValid());
        QCOMPARE(window.Tabs()->count(), 2);
        // Active tab unchanged.
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.ActiveSession(), originalSession);
    }

    static void TestActivateTabRefreshesActiveSessionAlias()
    {
        TestWindow window;
        LogSession *first = window.ActiveSession();
        QVERIFY(first != nullptr);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.ActiveSession(), first);

        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.Tabs()->currentIndex(), 1);
        QVERIFY(window.ActiveSession() != first);
    }

    static void TestHostedSessionsGrowsWithTabs()
    {
        TestWindow window;
        QCOMPARE(window.Tabs()->Sessions().size(), static_cast<std::size_t>(1));
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->Sessions().size(), static_cast<std::size_t>(2));
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->Sessions().size(), static_cast<std::size_t>(3));
    }

    static void TestATabIsFoundByItsSession()
    {
        TestWindow window;
        const LogSession *const first = window.ActiveSession();
        const LogSession *const second = window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->IndexOf(first), 0);
        QCOMPARE(window.Tabs()->IndexOf(second), 1);
        QCOMPARE(window.Tabs()->IndexOf(nullptr), -1);
    }

    static void TestCloseTabRemovesFromStripAndVector()
    {
        TestWindow window;
        LogSession *first = window.ActiveSession();
        const LogSession *const second = window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);

        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        // Active tab is still index 0 with the original session.
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.ActiveSession(), first);
        QCOMPARE(window.Tabs()->IndexOf(second), -1);
    }

    static void TestClosingActiveTabActivatesSurvivingTab()
    {
        TestWindow window;
        LogSession *first = window.ActiveSession();
        const SessionInstanceId secondId = window.Tabs()->AddTab()->InstanceId();
        QCOMPARE(window.ActiveSession()->InstanceId(), secondId);

        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        // Active tab falls back to the original.
        QCOMPARE(window.ActiveSession(), first);
    }

    static void TestClosingLastTabKeepsWindowOpenAndBlank()
    {
        const QTemporaryDir temp;
        const QString path = WriteJsonlFixture(temp.filePath(QStringLiteral("rows.jsonl")), 3);
        TestWindow window;
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const LogTableView *table = window.Tabs()->ViewAt(0)->TableView();
        QVERIFY(table->ShowsStartPage());

        LoadFileIntoActiveTab(window, path);
        QVERIFY(!table->ShowsStartPage());
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.ActiveSession()->Model()->rowCount(), 0);
        QVERIFY(!window.ActiveSession()->Source().Descriptor().has_value());
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage());
        QVERIFY(!window.Tabs()->tabBar()->isVisible());

        // Closing a blank tab changes nothing.
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QCOMPARE(window.Tabs()->count(), 1);

        MakeUnsavedChange(*window.ActiveSession());
        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QVERIFY(!window.ActiveSession()->HasUnsavedChanges());
        QVERIFY(!window.Tabs()->tabBar()->isVisible());
    }

    static void TestLogWithoutValidRowsHidesStartPage()
    {
        const QTemporaryDir temp;
        const QString path = temp.filePath(QStringLiteral("broken.jsonl"));
        {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("{\"level\": \n{\"level\" \"info\"\n{broken\n");
        }
        TestWindow window;
        window.show();
        LogModel *model = window.ActiveSession()->Model();
        const LogTableView *table = window.Tabs()->ViewAt(0)->TableView();
        const QSignalSpy finished(model, &LogModel::streamingFinished);
        window.Opener()->Open({path});
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= 1, 60000);
        QCOMPARE(model->rowCount(), 0);
        QVERIFY(!table->ShowsStartPage());
        QVERIFY(window.Tabs()->tabBar()->isVisible());

        window.CloseTab(0);
        QVERIFY(window.isVisible());
        QVERIFY(table->ShowsStartPage());
        QVERIFY(!window.Tabs()->tabBar()->isVisible());
    }

    /** Loading a saved session names its source without opening it, so no log is open yet. */
    static void TestConfigurationWithUnopenedStreamOffersToListen()
    {
        const QTemporaryDir temp;
        const QString path = temp.filePath(QStringLiteral("network_session.json"));
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "Message", .keys = {"message"}});
        configuration.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::NetworkStream,
            .locators = {{.path = "tcp://127.0.0.1:9000", .key = "tcp://127.0.0.1:9000"}},
        };
        loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Full);

        TestWindow window;
        window.show();
        window.ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(path)), path
        );
        QVERIFY(window.ActiveSession()->Source().Descriptor().has_value());
        QVERIFY(window.Tabs()->tabBar()->isVisible());
        QVERIFY2(
            !window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage(), "the tab offers to listen instead of to open logs"
        );

        window.CloseTab(0);
        QVERIFY(!window.ActiveSession()->Source().Descriptor().has_value());
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("Untitled"));
        QVERIFY(!window.Tabs()->tabBar()->isVisible());
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage());
    }

    static void TestClosingLastTabClearsLoadedConfiguration()
    {
        const QTemporaryDir temp;
        const QString path = temp.filePath(QStringLiteral("columns.json"));
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "Message", .keys = {"message"}});
        loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Full);

        TestWindow window;
        window.ActiveSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(path)), path
        );
        QCOMPARE(window.ActiveSession()->Model()->columnCount(), 1);

        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.ActiveSession()->Model()->columnCount(), 0);
    }

    static void TestMissingFileLeavesWindowBlank()
    {
        const QTemporaryDir temp;
        TestWindow window;
        window.show();
        const QTabBar *bar = window.Tabs()->tabBar();
        window.Opener()->Open({temp.filePath(QStringLiteral("missing.jsonl"))});
        QTRY_VERIFY_WITH_TIMEOUT(!window.ActiveSession()->Loader()->IsOpeningFile(), 60000);
        QCoreApplication::processEvents();
        QVERIFY(window.ActiveSession()->IsBlank());
        QVERIFY(!bar->isVisible());
        QVERIFY(window.Tabs()->ViewAt(0)->TableView()->ShowsStartPage());
    }

    static void TestAcceptingUnchangedTabNameKeepsAutomaticName()
    {
        TestWindow window;
        window.show();
        QTabBar *bar = window.Tabs()->tabBar();
        window.Tabs()->StartRename(0);
        auto *editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(editor, &enter);
        QVERIFY(window.ActiveSession()->CustomTabLabel().isEmpty());
        QVERIFY(!bar->isVisible());
    }

    static void TestTabActionsHaveTheirShortcuts()
    {
        const TestWindow window;
        const auto shortcuts = [&window](const char *name) {
            return QKeySequence::listToString(window.Action(name)->shortcuts(), QKeySequence::PortableText);
        };
        QCOMPARE(shortcuts("actionNewTab"), QStringLiteral("Ctrl+T; Ctrl+N"));
        QCOMPARE(shortcuts("actionNewSession"), QString());
        QCOMPARE(shortcuts("actionCloseTab"), QStringLiteral("Ctrl+W"));
        QCOMPARE(shortcuts("actionNextTab"), QStringLiteral("Ctrl+Tab; Ctrl+PgDown"));
        QCOMPARE(shortcuts("actionPreviousTab"), QStringLiteral("Ctrl+Shift+Tab; Ctrl+PgUp"));
        QCOMPARE(shortcuts("actionRenameTab"), QStringLiteral("F2"));
        // Ctrl+Shift+T follows the newest row.
    }

    static void TestNextPreviousTabWrapsAtBoundary()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 3);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        for (const int expected : {1, 2, 0})
        {
            window.Trigger("actionNextTab");
            QCOMPARE(window.Tabs()->currentIndex(), expected);
        }
        window.Trigger("actionPreviousTab");
        QCOMPARE(window.Tabs()->currentIndex(), 2);
    }

    static void TestSameSessionActivationIsIdempotent()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        QCOMPARE(window.Tabs()->currentIndex(), 1);
        LogSession *session = window.ActiveSession();
        // Re-activating the same tab must NOT tear down and rebind.
        window.Tabs()->setCurrentIndex(1);
        QCOMPARE(window.ActiveSession(), session);
    }

    static void TestTabChromeReflectsDirtyMarker()
    {
        // Non-`const` because the test observably mutates `window` state
        // through `ActiveSession()->MarkFiltersDirty()`. Marking
        // `window` const would satisfy `misc-const-correctness`
        // (since `ActiveSession()` is a const method returning a
        // non-const pointer) but would encode a false claim.
        TestWindow window; // NOLINT(misc-const-correctness)
        QVERIFY(window.Tabs() != nullptr);
        const QString cleanLabel = window.Tabs()->tabText(0);
        QVERIFY(!cleanLabel.contains(QStringLiteral("\u25CF"))); // bullet marker
        // Dirty the session; presentationChanged fans through the
        // ctor-installed subscription which calls RefreshTabChrome.
        MakeUnsavedChange(*window.ActiveSession());
        QTRY_VERIFY_WITH_TIMEOUT(window.Tabs()->tabText(0).contains(QStringLiteral("\u25CF")), 60000);
        window.ActiveSession()->ClearFiltersDirty();
    }

    static void TestBackgroundTabDestructionDoesNotAffectActive()
    {
        TestWindow window;
        LogSession *first = window.ActiveSession();
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        QVERIFY(window.Tabs()->SessionAt(1) != nullptr);
        QVERIFY(window.Tabs()->SessionAt(1) != first);

        // Close the background tab (index 1).
        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        // Active tab is untouched.
        QCOMPARE(window.ActiveSession(), first);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
    }

    // Closing a background tab must not swap the
    // strip's current index onto the closing tab and then leave the
    // user on a neighbour. The three-tab case distinguishes the
    // active tab from both closing and surviving background tabs.

    static void TestClosingBackgroundTabKeepsActiveTabUnchanged()
    {
        TestWindow window;
        LogSession *first = window.ActiveSession();
        window.Tabs()->AddTab(/*select=*/false);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 3);
        QCOMPARE(window.Tabs()->currentIndex(), 0);

        // Close the middle (background) tab. Active must stay on tab 0.
        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.ActiveSession(), first);
    }

    static void TestClosingBackgroundTabPreservesActiveOnEnd()
    {
        TestWindow window;
        LogSession *first = window.ActiveSession();
        window.Tabs()->AddTab(/*select=*/false);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 3);

        // Close the LAST (background) tab. Active must stay on tab 0.
        window.CloseTab(2);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 0);
        QCOMPARE(window.ActiveSession(), first);
    }

    // A background tab's dirty state contributes to the window's
    // aggregate modified marker.

    static void TestBackgroundTabDirtyFlipsWindowModified()
    {
        TestWindow window; // NOLINT(misc-const-correctness)
        QVERIFY(!window.isWindowModified());
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 0);

        LogSession *background = window.Tabs()->SessionAt(1);
        QVERIFY(background != nullptr);
        QVERIFY(background != window.ActiveSession());

        // Dirty the BACKGROUND session; the persistent per-tab
        // `filtersDirtyChanged` connect installed in `AddNewTab`
        // must fan through `UpdateWindowTitle`.
        MakeUnsavedChange(*background);
        QVERIFY(window.isWindowModified());

        background->ClearFiltersDirty();
        QVERIFY(!window.isWindowModified());
    }

    // A background tab's `presentationChanged` signal refreshes its
    // own chrome while the tab remains inactive.

    static void TestBackgroundTabChromeRefreshesOnPresentationChange()
    {
        TestWindow window;
        QVERIFY(window.Tabs() != nullptr);
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->currentIndex(), 0);

        LogSession *background = window.Tabs()->SessionAt(1);
        QVERIFY(background != nullptr);
        const QString cleanLabel = window.Tabs()->tabText(1);
        QVERIFY(!cleanLabel.contains(QStringLiteral("\u25CF")));

        // Dirty the background session; its own persistent
        // `presentationChanged` connect must fire `RefreshTabChrome`
        // for tab index 1 (not the currently-active tab 0).
        MakeUnsavedChange(*background);
        QTRY_VERIFY_WITH_TIMEOUT(window.Tabs()->tabText(1).contains(QStringLiteral("\u25CF")), 60000);
        // The active tab (0) is NOT dirtied and must not gain the marker.
        QVERIFY(!window.Tabs()->tabText(0).contains(QStringLiteral("\u25CF")));

        background->ClearFiltersDirty();
    }

    // `Ctrl+Shift+T` is owned by
    // `actionFollowTail` (`main_window.ui:401`). Any other window
    // action binding the same sequence would trigger Qt's "ambiguous
    // shortcut overload" the moment follow-tail was enabled.

    static void TestCtrlShiftTIsNotStolenFromFollowTail()
    {
        const TestWindow window;
        const QKeySequence followTailKey(QStringLiteral("Ctrl+Shift+T"));
        int owners = 0;
        for (const QAction *action : window.actions())
        {
            if (action != nullptr && action->shortcut() == followTailKey)
            {
                ++owners;
            }
        }
        // Also search descendant actions (menu items live on child
        // menus, not directly on the window's action list).
        for (const QAction *action : window.findChildren<QAction *>())
        {
            if (action != nullptr && action->shortcut() == followTailKey)
            {
                if (action->objectName() != QStringLiteral("actionFollowTail"))
                {
                    QFAIL(qPrintable(
                        QStringLiteral("Non-followTail action `%1` bound Ctrl+Shift+T.").arg(action->objectName())
                    ));
                }
            }
        }
        // Sanity: `actionFollowTail` itself must still own the sequence.
        auto *followTail = window.findChild<QAction *>(QStringLiteral("actionFollowTail"));
        QVERIFY(followTail != nullptr);
        QCOMPARE(followTail->shortcut(), followTailKey);
        Q_UNUSED(owners);
    }

    // `CloseTabAtIndex` must
    // cancel workers BEFORE it mutates `mTabs` so any
    // `presentationChanged` fired by cancel-side effects (see
    // `ClearApplyEmbeddedBundleConfig`) resolves through
    // `TabIndexForSession` against a consistent `mTabs` <->
    // `mTabWidget` mirror -- otherwise the outgoing label writes onto
    // a shifted neighbour tab.
    // A real decompression cancel is not required to verify that
    // after closing a middle
    // tab the remaining labels are stable (no neighbour got the
    // closed tab's label spliced in).

    static void TestClosingMiddleTabDoesNotStompNeighbourLabels()
    {
        TestWindow window;
        QVERIFY(window.Tabs() != nullptr);
        window.Tabs()->AddTab(/*select=*/false); // tab 1
        window.Tabs()->AddTab(/*select=*/false); // tab 2
        QCOMPARE(window.Tabs()->count(), 3);

        // Give each tab a distinct sentinel label via its session's
        // presentation snapshot. Marking dirty flips the label
        // prefix, which is a stable, observable difference across
        // tabs without any file I/O.
        const LogSession *middle = window.Tabs()->SessionAt(1);
        LogSession *tail = window.Tabs()->SessionAt(2);
        QVERIFY(middle != nullptr);
        QVERIFY(tail != nullptr);
        if (middle == nullptr || tail == nullptr)
        {
            return;
        }
        MakeUnsavedChange(*tail);
        // Give the presentationChanged fanout a chance to land.
        QTRY_VERIFY_WITH_TIMEOUT(window.Tabs()->tabText(2).contains(QStringLiteral("\u25CF")), 60000);
        const QString tailLabelBefore = window.Tabs()->tabText(2);

        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 2);
        // The dirty tail tab shifted into index 1 but its label must
        // still be the dirty label -- not the outgoing middle tab's
        // clean "Untitled".
        const QString newIndex1Label = window.Tabs()->tabText(1);
        QVERIFY2(
            newIndex1Label.contains(QStringLiteral("\u25CF")),
            "Neighbour tab lost its dirty marker after middle tab close (cancel-before-erase regression)."
        );
        QCOMPARE(newIndex1Label, tailLabelBefore);
    }

    // Tab-management shortcuts use `Qt::WindowShortcut`, not
    // `Qt::ApplicationShortcut`. Application scope makes identical
    // shortcuts across multiple `MainWindow`s ambiguous the moment
    // the user opens a second window and presses Ctrl+T / Ctrl+W.

    static void TestTabShortcutsUseWindowScope()
    {
        const TestWindow window;
        const std::vector<QString> tabActionNames = {
            QStringLiteral("actionNewTab"),
            QStringLiteral("actionCloseTab"),
            QStringLiteral("actionNextTab"),
            QStringLiteral("actionPreviousTab"),
        };
        for (const QAction *action : window.findChildren<QAction *>())
        {
            if (action == nullptr)
            {
                continue;
            }
            const QString name = action->objectName();
            // Match either by object name or by shortcut text --
            // some code paths assign both.
            const QString ks = action->shortcut().toString(QKeySequence::PortableText);
            const bool isTabAction = ks == QStringLiteral("Ctrl+T") || ks == QStringLiteral("Ctrl+W") ||
                                     ks == QStringLiteral("Ctrl+Tab") || ks == QStringLiteral("Ctrl+Shift+Tab");
            if (!isTabAction)
            {
                continue;
            }
            QVERIFY2(
                action->shortcutContext() == Qt::WindowShortcut,
                qPrintable(QStringLiteral(
                               "Tab action `%1` (%2) must use Qt::WindowShortcut to avoid ambiguity "
                               "across multiple MainWindows."
                )
                               .arg(name, ks))
            );
        }
    }

    // Destructive-open paths (stdin, network, log
    // stream, Recent Sessions) must NOT clobber a tab that has
    // content. They route through `EnsureFreshActiveTab`, which
    // adds a new foreground tab when the active tab is non-empty.
    // Only a truly empty active tab (no source, no rows) is reused.

    static void TestEnsureFreshActiveTabReusesEmptyTab()
    {
        TestWindow window;
        // Fresh window: single Untitled tab, no source, no rows.
        QCOMPARE(window.Tabs()->count(), 1);
        const LogSession *originalSession = window.ActiveSession();
        QVERIFY(originalSession != nullptr);

        window.Opener()->SelectEmptyTab();

        // No new tab created; the empty tab was reused.
        QCOMPARE(window.Tabs()->count(), 1);
        QCOMPARE(window.ActiveSession(), originalSession);
    }

    static void TestEnsureFreshActiveTabAddsTabWhenActiveHasSource()
    {
        TestWindow window;
        QCOMPARE(window.Tabs()->count(), 1);
        LogSession *originalSession = window.ActiveSession();
        QVERIFY(originalSession != nullptr);

        // Simulate a bound source on the active tab (no rows, but
        // `Source().Descriptor().has_value()` is the gate that switches
        // `EnsureFreshActiveTab` from reuse to add).
        loglib::SourceDescriptor src;
        src.kind = loglib::SourceDescriptor::Kind::File;
        src.locators = {{.path = std::string{"/tmp/pretend.log"}, .key = std::string{"/tmp/pretend.log"}}};
        FakeSource(*originalSession).Describe(src);

        window.Opener()->SelectEmptyTab();

        QCOMPARE(window.Tabs()->count(), 2);
        // Newly-added tab is the active one.
        QVERIFY(window.ActiveSession() != originalSession);
        // Original tab (index 0) is preserved with its bound source.
        QCOMPARE(window.Tabs()->SessionAt(0), originalSession);
        QVERIFY(window.Tabs()->SessionAt(0)->Source().Descriptor().has_value());
    }

    // Two independent static sessions share no mutable state:
    // separate source descriptors, separate simple-mode filter
    // leaves, separate sort state, separate dirty flags. The tab
    // shell must not project one tab's state into another.

    static void TestTwoStaticTabsHaveIndependentSourceState()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        QCOMPARE(window.Tabs()->count(), 2);
        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }
        QVERIFY(sessionA != sessionB);

        // Distinct locator sets: no dedup key should collide across
        // sessions and no locator should leak.
        loglib::SourceDescriptor srcA;
        srcA.kind = loglib::SourceDescriptor::Kind::File;
        srcA.locators = {
            {.path = std::string{"/tmp/a.log"}, .key = std::string{"/tmp/a.log"}},
            {.path = std::string{"/tmp/a.log.1"}, .key = std::string{"/tmp/a.log.1"}},
        };
        FakeSource(*sessionA).Describe(srcA);

        loglib::SourceDescriptor srcB;
        srcB.kind = loglib::SourceDescriptor::Kind::File;
        srcB.locators = {{.path = std::string{"/tmp/b.log"}, .key = std::string{"/tmp/b.log"}}};
        FakeSource(*sessionB).Describe(srcB);

        QVERIFY(sessionA->Source().Descriptor().has_value());
        QVERIFY(sessionB->Source().Descriptor().has_value());
        QCOMPARE(sessionA->Source().Descriptor()->locators.size(), std::size_t{2});
        QCOMPARE(sessionB->Source().Descriptor()->locators.size(), std::size_t{1});
        QCOMPARE(sessionA->Source().Descriptor()->locators.front().path, std::string{"/tmp/a.log"});
        QCOMPARE(sessionB->Source().Descriptor()->locators.front().path, std::string{"/tmp/b.log"});
    }

    static void TestTwoStaticTabsHaveIndependentDirtyState()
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

        QVERIFY(!sessionA->HasUnsavedChanges());
        QVERIFY(!sessionB->HasUnsavedChanges());

        MakeUnsavedChange(*sessionA);
        QVERIFY(sessionA->HasUnsavedChanges());
        QVERIFY2(!sessionB->HasUnsavedChanges(), "MarkFiltersDirty on session A must not flip session B's dirty flag.");

        MakeUnsavedChange(*sessionB);
        sessionA->ClearFiltersDirty();
        QVERIFY(!sessionA->HasUnsavedChanges());
        QVERIFY2(
            sessionB->HasUnsavedChanges(), "ClearFiltersDirty on session A must not clear session B's dirty flag."
        );
    }

    static void TestTwoStaticTabsHaveIndependentFilters()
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

        sessionA->Filters().Set("leaf-A", {});
        sessionB->Filters().Set("leaf-B", {});

        QCOMPARE(sessionA->Filters().Order().size(), std::size_t{1});
        QCOMPARE(sessionB->Filters().Order().size(), std::size_t{1});
        QCOMPARE(sessionA->Filters().Order().front(), std::string{"leaf-A"});
        QCOMPARE(sessionB->Filters().Order().front(), std::string{"leaf-B"});
        QVERIFY(sessionA->Filters().ById().contains(std::string{"leaf-A"}));
        QVERIFY(!sessionA->Filters().ById().contains(std::string{"leaf-B"}));
        QVERIFY(sessionB->Filters().ById().contains(std::string{"leaf-B"}));
        QVERIFY(!sessionB->Filters().ById().contains(std::string{"leaf-A"}));
    }

    static void TestTwoStaticTabsHaveIndependentModels()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        const LogSession *sessionA = window.Tabs()->SessionAt(0);
        const LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr);
        QVERIFY(sessionB != nullptr);
        if (sessionA == nullptr || sessionB == nullptr)
        {
            return;
        }
        QVERIFY(sessionA->Model() != nullptr);
        QVERIFY(sessionB->Model() != nullptr);
        QVERIFY2(
            sessionA->Model() != sessionB->Model(),
            "Each tab must own a distinct LogModel; sharing one would collapse "
            "rows/columns/streaming across the tab strip."
        );
        QVERIFY2(sessionA->Anchors() != sessionB->Anchors(), "Each tab must own a distinct AnchorManager.");
        QVERIFY2(sessionA->Highlights() != sessionB->Highlights(), "Each tab must own a distinct HighlightRuleSet.");
        QVERIFY2(sessionA->FilterProxy() != sessionB->FilterProxy(), "Each tab must own a distinct LogFilterModel.");
    }

    // Decompression completion origin comes from the watcher that
    // finished, looked up in the hosted-tab registry.

    static void TestACapturedWindowHasTheAutomaticTabTitles()
    {
        TestWindow window;
        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }

        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {
            {.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}},
            {.path = std::string{"C:/logs/app.log.1"}, .key = std::string{"C:/logs/app.log.1"}},
        };
        FakeSource(*session).Describe(fileSource);
        const SavedWindow captured = window.CaptureWindow();
        QVERIFY(!captured.tabs.empty());
        QCOMPARE(captured.tabs.front().title, QStringLiteral("app.log + 1 more"));
        QVERIFY(captured.tabs.front().customTitle.isEmpty());
    }

    static void TestACapturedWindowHasTheCustomTabTitle()
    {
        TestWindow window;
        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        if (session == nullptr)
        {
            return;
        }

        loglib::SourceDescriptor fileSource;
        fileSource.kind = loglib::SourceDescriptor::Kind::File;
        fileSource.locators = {{.path = std::string{"C:/logs/app.log"}, .key = std::string{"C:/logs/app.log"}}};
        FakeSource(*session).Describe(fileSource);
        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QStringLiteral("Incident 42"));
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("Incident 42"));
        QCOMPARE(session->CustomTabLabel(), QStringLiteral("Incident 42"));

        const SavedWindow captured = window.CaptureWindow();
        QVERIFY(!captured.tabs.empty());
        QCOMPARE(captured.tabs.front().customTitle, QStringLiteral("Incident 42"));

        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QString{});
        QCOMPARE(session->CustomTabLabel(), QString{});
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("app.log"));
    }

    static void TestARestoredWindowHasTheCustomTabTitle()
    {
        SavedWindow snapshot;
        snapshot.tabs = {
            {.session = {}, .title = QStringLiteral("app.log"), .customTitle = QStringLiteral("Incident 42")},
        };

        TestWindow restored;
        QVERIFY(restored.RestoreWindow(snapshot).isEmpty());
        QCOMPARE(restored.Tabs()->count(), 1);
        QCOMPARE(restored.Tabs()->tabText(0), QStringLiteral("Incident 42"));
        QVERIFY(restored.ActiveSession() != nullptr);
        QCOMPARE(restored.ActiveSession()->CustomTabLabel(), QStringLiteral("Incident 42"));
    }

    static void TestNewSessionClearsCustomTabLabel()
    {
        TestWindow window;
        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QStringLiteral("Keep this"));
        QCOMPARE(window.Tabs()->tabText(0), QStringLiteral("Keep this"));
        window.Trigger("actionNewSession");
        QVERIFY(window.ActiveSession() != nullptr);
        QVERIFY(window.ActiveSession()->CustomTabLabel().isEmpty());
        QVERIFY(window.Tabs()->tabText(0).startsWith(QStringLiteral("Untitled")));
    }

    static void TestATabIsRenamedInItsPlace()
    {
        TestWindow window;
        QVERIFY(window.Tabs() != nullptr);
        QTabBar *bar = window.Tabs()->tabBar();
        QVERIFY(bar != nullptr);

        window.Trigger("actionRenameTab");
        auto *editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        QCOMPARE(editor->text(), QStringLiteral("Untitled"));
        editor->setText(QStringLiteral("Renamed"));
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(editor, &enter);
        QTRY_COMPARE(window.Tabs()->tabText(0), QStringLiteral("Renamed"));
        QVERIFY(window.ActiveSession() != nullptr);
        QCOMPARE(window.ActiveSession()->CustomTabLabel(), QStringLiteral("Renamed"));
    }

    static void TestOnlyOneTabIsRenamedAtATime()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        QTabBar *const bar = window.Tabs()->tabBar();
        const auto editor = [bar] {
            const QList<QLineEdit *> editors = bar->findChildren<QLineEdit *>(QStringLiteral("tabRenameEditor"));
            return editors.isEmpty() ? nullptr : editors.back();
        };
        window.Trigger("actionRenameTab");
        QLineEdit *const first = editor();
        QVERIFY(first != nullptr);
        first->setText(QStringLiteral("Unfinished"));
        // The same tab keeps its editor, and the text is selected again.
        window.Tabs()->StartRename(1);
        QCOMPARE(editor(), first);
        QCOMPARE(first->selectedText(), QStringLiteral("Unfinished"));

        window.Tabs()->StartRename(0);
        QVERIFY(editor() != first);
        QVERIFY(window.Tabs()->SessionAt(1)->CustomTabLabel().isEmpty());
        window.CloseTab(0);
        QCOMPARE(window.Tabs()->count(), 1);
        QTRY_VERIFY(editor() == nullptr);
    }

    static void TestTabMenuRenamesTheTabUnderThePointer()
    {
        TestWindow window;
        window.Tabs()->AddTab();
        QTabBar *const bar = window.Tabs()->tabBar();
        emit bar->customContextMenuRequested(bar->tabRect(0).center());
        auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu != nullptr);
        menu->setActiveAction(menu->actions().constFirst());
        QTest::keyClick(menu, Qt::Key_Return);
        auto *const editor = bar->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        QVERIFY(editor != nullptr);
        editor->setText(QStringLiteral("First"));
        QTest::keyClick(editor, Qt::Key_Return);
        QCOMPARE(window.Tabs()->SessionAt(0)->CustomTabLabel(), QStringLiteral("First"));
        QVERIFY(window.Tabs()->SessionAt(1)->CustomTabLabel().isEmpty());
    }

    static void TestMessagesOfABackgroundTabWaitForIt()
    {
        TestWindow window;
        LogSession *const background = window.ActiveSession();
        window.Tabs()->AddTab();
        background->ShowFailure(QStringLiteral("Export Failed"), QStringLiteral("The disk is full."));
        background->ShowStatus(QStringLiteral("Something happened."));
        QVERIFY(TestPrompts().Messages().isEmpty());

        window.Tabs()->setCurrentIndex(0);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QCOMPARE(TestPrompts().Messages().first().title, QStringLiteral("Export Failed"));
        QCOMPARE(TestPrompts().Messages().first().text, QStringLiteral("The disk is full."));
        QCOMPARE(window.statusBar()->currentMessage(), QStringLiteral("Something happened."));

        // They are shown once.
        window.Tabs()->setCurrentIndex(1);
        window.Tabs()->setCurrentIndex(0);
        QCOMPARE(TestPrompts().Messages().size(), 1);
    }

    /** The message above the table is not visible in a tab that is not selected, so the tab itself has to say it. */
    static void TestARestoredTabSaysThatItsLogCannotBeOpened()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("missing.jsonl"));
        loglib::LogConfiguration saved;
        saved.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = {{.path = path.toStdString(), .key = logapp::PathKeyOf(path)}},
        };

        TestWindow window;
        SessionTabs *const tabs = window.Tabs();
        tabs->AddTab();
        LogSession *const session = tabs->SessionAt(0);
        session->Loader()->OpenSession(saved, {});
        QTRY_VERIFY2_WITH_TIMEOUT(
            tabs->tabText(0).contains(QStringLiteral("Failed")), qPrintable(tabs->tabText(0)), 60000
        );
        session->Loader()->ClearOpenFailures();
        QCOMPARE(tabs->tabText(0), QStringLiteral("missing.jsonl"));
    }

    static void TestAFailureWaitsForItsTabAndMarksIt()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        TestWindow window;
        SessionTabs *const tabs = window.Tabs();
        LogSession *const first = tabs->SessionAt(0);
        tabs->AddTab();

        emit first->failed(QStringLiteral("Export Failed"), QStringLiteral("disk full"));

        QVERIFY(TestPrompts().Messages().isEmpty());
        QVERIFY2(tabs->tabText(0).contains(QStringLiteral("Failed")), qPrintable(tabs->tabText(0)));
        // The only tab with a failure that nobody has seen does not look empty either.
        tabs->RemoveTab(1);
        QCOMPARE(TestPrompts().Messages().size(), 1);
        QCOMPARE(TestPrompts().Messages().first().title, QStringLiteral("Export Failed"));
        QVERIFY2(!tabs->tabText(0).contains(QStringLiteral("Failed")), qPrintable(tabs->tabText(0)));

        tabs->AddTab();
        tabs->setCurrentIndex(0);
        tabs->setCurrentIndex(1);
        QCOMPARE(TestPrompts().Messages().size(), 1);
    }

    static void TestTabChromeExposesOperationTextDirtyAndErrors()
    {
        TestWindow window;
        LogSession *session = window.ActiveSession();
        QVERIFY(session != nullptr);
        FakeSource(*session).StartStream(QStringLiteral("C:/very/long/path/to/application.log"));
        MakeUnsavedChange(*session);
        emit session->Model()->errorCountChanged(3);

        const QString tabText = window.Tabs()->tabText(0);
        QVERIFY(tabText.contains(QStringLiteral("application.log")));
        QVERIFY(tabText.contains(QStringLiteral("Live")));
        QVERIFY(tabText.contains(QStringLiteral("\u25CF")));
        QVERIFY(!window.Tabs()->tabIcon(0).isNull());

        const QString tooltip = window.Tabs()->tabToolTip(0);
        QVERIFY(tooltip.contains(QStringLiteral("C:/very/long/path/to/application.log")));
        QVERIFY(tooltip.contains(QStringLiteral("Live")));
        QVERIFY(tooltip.contains(QStringLiteral("Unsaved changes")));
        QVERIFY(tooltip.contains(QStringLiteral("3")));
    }

    static void TestTabDragReorderMovesHostedSessions()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        LogSession *first = window.Tabs()->SessionAt(0);
        LogSession *second = window.Tabs()->SessionAt(1);
        QVERIFY(first != nullptr && second != nullptr);
        window.Tabs()->tabBar()->moveTab(0, 1);
        QCOMPARE(window.Tabs()->SessionAt(0), second);
        QCOMPARE(window.Tabs()->SessionAt(1), first);
        QCOMPARE(window.Tabs()->count(), 2);
    }

    static void TestEachDropAreaOpensItsOwnWay()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("drop-a.jsonl")), 4);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("drop-b.jsonl")), 6);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        QVERIFY(window.acceptDrops());

        const LogSession *const first = window.ActiveSession();
        window.Drop({pathA});
        QTRY_COMPARE_WITH_TIMEOUT(first->Model()->rowCount(), 4, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!first->Source().IsActive(), 60000);
        QCOMPARE(window.Tabs()->count(), 1);

        window.Drop({pathB}, SessionOpener::Mode::AddToTab);
        QTRY_COMPARE_WITH_TIMEOUT(first->Model()->rowCount(), 10, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!first->Source().IsActive(), 60000);
        QCOMPARE(window.Tabs()->count(), 1);

        window.Drop({pathB});
        QCOMPARE(window.Tabs()->count(), 2);
        QVERIFY(window.ActiveSession() != first);
        QTRY_COMPARE_WITH_TIMEOUT(window.ActiveSession()->Model()->rowCount(), 6, 60000);
        QCOMPARE(first->Model()->rowCount(), 10);
    }

    static void TestOsFileOpenUsesEnsureFreshActiveTab()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString pathA = WriteJsonlFixture(temp.filePath(QStringLiteral("cli-a.jsonl")), 4);
        const QString pathB = WriteJsonlFixture(temp.filePath(QStringLiteral("cli-b.jsonl")), 7);
        QVERIFY(!pathA.isEmpty() && !pathB.isEmpty());

        TestWindow window;
        LoadFileIntoActiveTab(window, pathA);
        LogSession *busy = window.ActiveSession();
        QVERIFY(busy != nullptr);

        window.Opener()->SelectEmptyTab();
        QCOMPARE(window.Tabs()->count(), 2);
        QVERIFY(window.ActiveSession() != busy);

        LogModel *model = window.ActiveSession()->Model();
        QVERIFY(model != nullptr);
        QSignalSpy spy(model, &LogModel::streamingFinished);
        window.Opener()->OpenFromOutside({pathB});
        QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 60000);
        QCOMPARE(window.Tabs()->count(), 2);
        QCOMPARE(window.Tabs()->SessionAt(0), busy);
        QCOMPARE(model->rowCount(), 7);
    }

    static void TestClosingTheChangedTabClearsTheWindowMark()
    {
        TestWindow window;
        window.Tabs()->AddTab(/*select=*/false);
        MakeUnsavedChange(*window.Tabs()->SessionAt(1));
        QVERIFY(window.isWindowModified());

        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        window.CloseTab(1);
        QCOMPARE(window.Tabs()->count(), 1);
        QVERIFY(!window.isWindowModified());
    }

    static void TestMenusAndTabsShowAmpersands()
    {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.filePath(QStringLiteral("log.jsonl"));
        QVERIFY(AppendText(log, "{\"R&D\":\"a & b\"}\n{\"R&D\":\"c\"}\n"));

        TestWindow window;
        LoadFileIntoActiveTab(window, log);
        window.ActiveSession()->Filters().Set(
            "text",
            {
                .condition = {
                    .columnKeys = {"R&D"},
                    .test = loglib::TextCondition{.match = loglib::TextMatch::Contains, .pattern = "a & b"},
                },
            }
        );
        window.Tabs()->SessionAt(0)->SetCustomTabLabel(QStringLiteral("R&D logs"));

        // Two ampersands in the text show as one.
        QVERIFY(window.Tabs()->tabText(0).contains(QStringLiteral("R&&D logs")));

        const auto texts = [](const QMenu *menu) {
            QStringList result;
            for (const QAction *action : menu->actions())
            {
                result.append(action->text());
            }
            return result;
        };
        const auto *filtersMenu = window.findChild<QMenu *>(QStringLiteral("menuFilters"));
        QVERIFY(filtersMenu != nullptr);
        QVERIFY(texts(filtersMenu).contains(QStringLiteral("a && b")));

        const std::unique_ptr<QMenu> headerMenu(window.findChild<ColumnMenus *>()->CreateHeaderMenu(0));
        QVERIFY(headerMenu != nullptr);
        QVERIFY(texts(headerMenu.get()).contains(QStringLiteral("Hide \"R&&D\"")));
        QVERIFY(texts(headerMenu.get()).contains(QStringLiteral("a && b")));
        for (const QString &text : texts(headerMenu.get()))
        {
            QVERIFY2(!text.contains(QStringLiteral("R&D")), qPrintable(text));
        }
    }
};

QTEST_MAIN(SessionTabsWindowTest)
#include "session_tabs_window_test.moc"
