// Tests for `LogSessionView` behavior and ownership of its table
// and overview-rail subtree.

#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/overview_rail_widget.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QAbstractItemView>
#include <QApplication>
#include <QFont>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QObject>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QVBoxLayout>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LogSessionViewTest : public QObject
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
    }

    static void TestNoticeSaysThatTheFilterHidesEveryRow()
    {
        TestTab tab;
        QVERIFY(tab.Open("{\"msg\":\"one\"}\n{\"msg\":\"two\"}\n"));
        const auto notice = [&tab] { return tab.view.findChild<QWidget *>(QStringLiteral("noRowsNotice")); };
        QVERIFY(notice() == nullptr);
        const auto hideEveryRow = [&tab] {
            tab.session.Filters().Set(
                "a", {.condition = {.columnKeys = {"msg"}, .test = loglib::TextCondition{.pattern = "three"}}}
            );
        };
        hideEveryRow();
        QVERIFY(notice() != nullptr);
        QVERIFY(!notice()->isHidden());
        QCOMPARE(
            notice()->findChild<QLabel *>(QStringLiteral("noRowsNoticeCount"))->text(),
            QStringLiteral("2 rows are hidden.")
        );
        // The window runs the commands.
        const QSignalSpy clear(&tab.view, &LogSessionView::clearFiltersRequested);
        const QSignalSpy advanced(&tab.view, &LogSessionView::advancedFilterRequested);
        notice()->findChild<QPushButton *>(QStringLiteral("noRowsClearFiltersButton"))->click();
        notice()->findChild<QPushButton *>(QStringLiteral("noRowsAdvancedFilterButton"))->click();
        QCOMPARE(clear.count(), 1);
        QCOMPARE(advanced.count(), 1);

        tab.session.Filters().Clear();
        QVERIFY(notice()->isHidden());
        hideEveryRow();
        QVERIFY(!notice()->isHidden());
        tab.session.Filters().Remove("a");
        QVERIFY(notice()->isHidden());
    }

    static void TestViewBindsToInjectedSessionForLifetime()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QVERIFY(view->Session() == session.get());
    }

    // The guarded session pointer must clear if teardown destroys
    // the session before its view.
    static void TestSessionPointerClearsWhenSessionDestroyedFirst()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        session.reset();
        QVERIFY(view->Session() == nullptr);
    }

    static void TestViewOwnsTableRailAndRailModelAsChildren()
    {
        // The view owns the complete table and overview-rail subtree.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());

        QVERIFY(view->TableView() != nullptr);
        QVERIFY(view->OverviewRail() != nullptr);
        QVERIFY(view->OverviewRailModelPtr() != nullptr);

        QCOMPARE(view->TableView()->parent(), view.get());
        // The table holds the rail while it is shown.
        QCOMPARE(view->OverviewRail()->parent(), view->TableView());
        QCOMPARE(view->OverviewRailModelPtr()->parent(), view.get());
    }

    static void TestTableViewFillsSessionViewLayout()
    {
        // The table occupies the session view's primary layout slot.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        auto *layout = qobject_cast<QVBoxLayout *>(view->layout());
        QVERIFY(layout != nullptr);
        QCOMPARE(layout->count(), 1);
        QCOMPARE(layout->itemAt(0)->widget(), view->TableView());
    }

    static void TestScrollToProxyRowOutOfRangeDoesNotDisengageFollowTail()
    {
        // Out-of-range rows return before follow-tail is disengaged.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(view.get(), &LogSessionView::followTailDisengageRequested);
        view->ScrollToProxyRow(0, /*replaceSelection=*/true);
        QCOMPARE(spy.count(), 0);
    }

    // Empty-session jump behavior.

    static void TestJumpToNewestRowOnEmptyModelIsNoOp()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        // Empty model: `rowCount() == 0`, method returns before
        // any scroll. Should not emit any signals or crash.
        QSignalSpy statusSpy(view.get(), &LogSessionView::statusMessageRequested);
        view->JumpToNewestRow();
        QCOMPARE(statusSpy.count(), 0);
    }

    // Per-tab progress strip behavior.

    static void TestProgressStripStartsHidden()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        // Lazy construction means the strip doesn't even exist
        // until `ShowOperationProgress` is called. `IsVisible()`
        // must return false either way.
        QVERIFY(!view->IsOperationProgressVisible());
    }

    static void TestShowOperationProgressMakesStripVisible()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        view->ShowOperationProgress(QStringLiteral("Decompressing test.gz"), 42);
        QVERIFY(view->IsOperationProgressVisible());
    }

    static void TestHideOperationProgressReturnsToHidden()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        view->ShowOperationProgress(QStringLiteral("Export"), 10);
        QVERIFY(view->IsOperationProgressVisible());
        view->HideOperationProgress();
        QVERIFY(!view->IsOperationProgressVisible());
    }

    static void TestProgressCancelButtonEmitsSignal()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        view->ShowOperationProgress(QStringLiteral("Test"), 50);
        QSignalSpy spy(view.get(), &LogSessionView::progressCancelRequested);
        // Locate the cancel button by object name (a hard-coded
        // widget-name lookup is fragile in general but the button
        // has a stable objectName set in the view's `EnsureProgressStrip`).
        auto *button = view->findChild<QPushButton *>(QStringLiteral("sessionProgressCancelButton"));
        QVERIFY(button != nullptr);
        button->click();
        QCOMPARE(spy.count(), 1);
    }

    static void TestUpdateOperationProgressOnHiddenStripIsNoOp()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        // Never shown -> hidden. `UpdateOperationProgress` must
        // not crash and must not construct the strip.
        view->UpdateOperationProgress(QStringLiteral("Ignore me"), 75);
        QVERIFY(!view->IsOperationProgressVisible());
        // No progress-bar child should exist yet (lazy alloc).
        auto *bar = view->findChild<QProgressBar *>(QStringLiteral("sessionProgressBar"));
        QVERIFY(bar == nullptr);
    }

    // A standalone view is fully model-bound after construction.

    static void TestTableViewIsBoundToSessionFilterProxyOnConstruction()
    {
        // `Initialise` binds the table to the session filter proxy
        // before construction returns.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QVERIFY(view->TableView()->model() != nullptr);
        QCOMPARE(view->TableView()->model(), session->FilterProxy());
    }

    static void TestTableViewHasNonNullSelectionModelOnConstruction()
    {
        // `setModel(...)` creates the selection model required by
        // navigation methods.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QVERIFY(view->TableView()->selectionModel() != nullptr);
    }

    static void TestTableViewSelectionDefaultsAreRowsWithExtendedMode()
    {
        // Row selection, extended mode, and solid row coloring are
        // log-view UX invariants.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QCOMPARE(view->TableView()->selectionBehavior(), QAbstractItemView::SelectRows);
        QCOMPARE(view->TableView()->selectionMode(), QAbstractItemView::ExtendedSelection);
        QCOMPARE(view->TableView()->alternatingRowColors(), false);
    }

    static void TestSourceRowsOfTheSelectionKeepTheOrderOfTheTable()
    {
        TestTab tab;
        QVERIFY(tab.Open("{\"n\":1}\n{\"n\":2}\n{\"n\":3}\n{\"n\":4}\n{\"n\":5}\n"));
        tab.Table()->sortByColumn(FindColumnByKeys(*tab.session.Model(), {"n"}), Qt::DescendingOrder);
        QCOMPARE(tab.view.SourceRows(true), std::vector<std::size_t>{});
        QCOMPARE(tab.view.SourceRows(false), (std::vector<std::size_t>{4, 3, 2, 1, 0}));

        QItemSelectionModel *const selection = tab.Table()->selectionModel();
        for (const int row : {4, 0, 1, 3, 1})
        {
            selection->select(
                tab.Table()->model()->index(row, 0), QItemSelectionModel::Toggle | QItemSelectionModel::Rows
            );
        }
        QCOMPARE(tab.view.SourceRows(true), (std::vector<std::size_t>{4, 1, 0}));
    }

    static void TestTableFollowsTheFontOfTheApplication()
    {
        const TestTab tab;
        const QFont original = QApplication::font();
        const auto restore = qScopeGuard([&original] { QApplication::setFont(original); });
        QFont larger = original;
        larger.setPointSize(original.pointSize() + 5);
        QApplication::setFont(larger);
        QTRY_COMPARE(tab.Table()->font().pointSize(), larger.pointSize());
        QCOMPARE(tab.Table()->horizontalHeader()->font().pointSize(), larger.pointSize());
        QVERIFY(tab.Table()->horizontalHeader()->font().bold());
    }

    // Hiding the overview rail must preserve session-view ownership.

    static void TestOverviewRailFollowsItsPreference()
    {
        const auto restore = qScopeGuard([] { TestSettings().SetShowOverviewRail(true); });
        LogSession session(Services().Session());
        const LogSessionView shown(&session);
        QCOMPARE(shown.OverviewRail()->parent(), shown.TableView());

        TestSettings().SetShowOverviewRail(false);
        QCOMPARE(shown.OverviewRail()->parent(), &shown);
        const LogSessionView hidden(&session);
        QCOMPARE(hidden.OverviewRail()->parent(), &hidden);
    }

    static void TestOverviewRailReparentedToViewOnHideStaysWithView()
    {
        // `SetOverviewRailVisible(false)` detaches the rail from
        // the table and reparents it onto the owning session view
        // (not the shell). Destroying the view must then reap the
        // rail even though the rail is no longer visually inside
        // the table.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        view->SetOverviewRailVisible(true);
        view->SetOverviewRailVisible(false);

        QPointer<OverviewRailWidget> railGuard = view->OverviewRail();
        QCOMPARE(railGuard->parent(), view.get());
        QVERIFY(railGuard->isHidden());

        view.reset();
        QVERIFY2(railGuard.isNull(), "Rail must die with the session view, not orphan onto shell");
    }

    static void TestOverviewRailParentSurvivesFullToggleCycle()
    {
        // Across an attach-detach-attach cycle, the rail is owned
        // by the table while attached and by the view while detached.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        auto *rail = view->OverviewRail();
        auto *table = view->TableView();

        QCOMPARE(rail->parent(), table);
        QVERIFY(table->OverviewRail() != nullptr);

        view->SetOverviewRailVisible(false);
        QCOMPARE(rail->parent(), view.get());
        QCOMPARE(table->OverviewRail(), static_cast<QWidget *>(nullptr));

        view->SetOverviewRailVisible(true);
        QCOMPARE(rail->parent(), table);
    }

    // Operation generations identify stale poll callbacks and bump
    // only on an in-flight rising edge.

    static void TestViewSubtreeSurvivesShellDestruction()
    {
        // Ownership contract: everything the view constructs is a
        // child of the view, not of the shell. So destroying a
        // *hypothetical parent* (the shell's central widget) must
        // reap the view AND its whole subtree together. The
        // `QPointer` sentinels prove the subtree died with the
        // view rather than surviving as orphan widgets that a
        // later shell teardown would then double-free.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto centralHost = std::make_unique<QWidget>();
        auto *view = new LogSessionView(session.get(), centralHost.get());
        QPointer<LogTableView> table = view->TableView();
        QPointer<OverviewRailWidget> rail = view->OverviewRail();
        QPointer<OverviewRailModel> railModel = view->OverviewRailModelPtr();
        QPointer<LogSessionView> viewGuard = view;

        centralHost.reset();

        QVERIFY(viewGuard.isNull());
        QVERIFY(table.isNull());
        QVERIFY(rail.isNull());
        QVERIFY(railModel.isNull());
    }
};

QTEST_MAIN(LogSessionViewTest)
#include "log_session_view_test.moc"
