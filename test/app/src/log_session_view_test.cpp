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

namespace
{

/** Drags the right border of a column by the given distance, as the user does. */
void DragBorder(QHeaderView *header, int column, int distance)
{
    const int border = header->sectionViewportPosition(column) + header->sectionSize(column) - 1;
    const QPoint from(border, header->height() / 2);
    const QPoint to = from + QPoint(distance, 0);
    QTest::mousePress(header->viewport(), Qt::LeftButton, {}, from);
    QTest::mouseMove(header->viewport(), to);
    QTest::mouseRelease(header->viewport(), Qt::LeftButton, {}, to);
}

/** Shows the view in a size that does not depend on the system. */
void ShowView(TestTab &tab)
{
    tab.view.resize(1000, 500);
    tab.view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tab.view));
}

/** Whether the column takes no more than its share of the visible table. */
bool IsCapped(const TestTab &tab, int column)
{
    return tab.Table()->horizontalHeader()->sectionSize(column) <=
           static_cast<int>(tab.Table()->viewport()->width() * 0.6);
}

/** A log whose first column has a long text. */
QByteArray LongLines()
{
    return "{\"msg\":\"" + QByteArray(5000, 'x') + "\",\"n\":1,\"z\":2}\n";
}

} // namespace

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

    // Empty-model navigation behavior.

    static void TestSelectSourceRowOnEmptyModelEmitsRowNotVisible()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(view.get(), &LogSessionView::rowNotVisible);
        // Row 0 is out-of-range on an empty model, so the view
        // emits the "row not visible" signal so the shell can
        // surface a status-bar message.
        view->SelectSourceRow(0);
        QCOMPARE(spy.count(), 1);
    }

    static void TestSelectSourceRowNegativeIndexEmitsRowNotVisible()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(view.get(), &LogSessionView::rowNotVisible);
        view->SelectSourceRow(-1);
        QCOMPARE(spy.count(), 1);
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

    // Header and delegate application behavior.

    static void TestApplyColumnVisibilityIsSafeOnEmptyModel()
    {
        // Column configuration is empty on a fresh session (no
        // load yet); the apply pass must not crash and must not
        // change any header state. This pins the "guard-and-
        // no-op" contract on an unwired session.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        view->ApplyColumnVisibility();
        QCOMPARE(view->TableView()->horizontalHeader()->count(), 0);
    }

    // Navigation bodies and parsing are driven directly without modals.

    static void TestExecuteGotoLineOnEmptyModelEmitsStatusMessage()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(view.get(), &LogSessionView::statusMessageRequested);
        view->ExecuteGotoLine(QStringLiteral("1"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("No log loaded."));
    }

    static void TestExecuteGotoTimestampOnEmptyModelEmitsStatusMessage()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(view.get(), &LogSessionView::statusMessageRequested);
        view->ExecuteGotoTimestamp(QStringLiteral("2024-04-28 12:34:56"), std::chrono::system_clock::now());
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("No log loaded."));
    }

    static void TestParseGotoTimestampRelativeShortcut()
    {
        // Pin the relative-shortcut branch: `-1h` resolves to
        // `now - 1 hour` regardless of TZ, always UTC (isNaive=false).
        const auto now = std::chrono::system_clock::from_time_t(1'700'000'000);
        const auto parsed = LogSessionView::ParseGotoTimestampInput(QStringLiteral("-1h"), {}, now);
        QVERIFY(parsed.has_value());
        QCOMPARE(parsed->isNaive, false);
        constexpr int64_t MICROS_PER_HOUR = 3'600LL * 1'000'000LL;
        const int64_t expected =
            std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count() - MICROS_PER_HOUR;
        QCOMPARE(parsed->micros, expected);
    }

    static void TestParseGotoTimestampInvalidReturnsNullopt()
    {
        const auto parsed = LogSessionView::ParseGotoTimestampInput(
            QStringLiteral("not a timestamp"), {}, std::chrono::system_clock::now()
        );
        QVERIFY(!parsed.has_value());
    }

    static void TestClearGotoStickyInputsOnEmptySessionIsSafe()
    {
        // An empty session returns before latching the timestamp;
        // clearing an unset sticky value remains safe.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        view->ExecuteGotoTimestamp(QStringLiteral("bad-input"), std::chrono::system_clock::now());
        QCOMPARE(view->LastGotoTimestampInput(), QString());
        view->ClearGotoStickyInputs();
        QCOMPARE(view->LastGotoTimestampInput(), QString());
    }

    static void TestClearGotoStickyInputsResetsLatchedValue()
    {
        TestTab tab;
        QVERIFY(
            tab.Open("{\"timestamp\":\"2024-04-28T10:00:01+00:00\"}\n{\"timestamp\":\"2024-04-28T10:00:02+00:00\"}\n")
        );
        const QString input = QStringLiteral("2024-04-28T10:00:02+00:00");
        tab.view.ExecuteGotoTimestamp(input, std::chrono::system_clock::now());
        QCOMPARE(tab.view.LastGotoTimestampInput(), input);
        tab.view.ClearGotoStickyInputs();
        QCOMPARE(tab.view.LastGotoTimestampInput(), QString());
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

    static void TestJumpToAnchorOnEmptyAnchorsEmitsStatusMessage()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(view.get(), &LogSessionView::statusMessageRequested);
        view->JumpToAnchor(/*forward=*/true);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("No anchors set."));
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

    static void TestTableViewSortingEnabledAndHeaderMovableOnConstruction()
    {
        // Sorting and movable header sections are view defaults.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QVERIFY(view->TableView()->isSortingEnabled());
        auto *header = view->TableView()->horizontalHeader();
        QVERIFY(header != nullptr);
        QVERIFY(header->sectionsMovable());
    }

    static void TestDraggedHeaderMovesTheColumnOfTheModel()
    {
        TestTab tab;
        QVERIFY(tab.Open("{\"a\":1,\"b\":2,\"c\":3}\n"));
        tab.view.SetColumnVisible(1, false);
        QHeaderView *const header = tab.Table()->horizontalHeader();
        header->moveSection(0, 2);
        const auto &columns = tab.Model()->Layout().Columns();
        QCOMPARE(columns[0].header, std::string("b"));
        QCOMPARE(columns[2].header, std::string("a"));
        for (int i = 0; i < header->count(); ++i)
        {
            QCOMPARE(header->visualIndex(i), i);
            QCOMPARE(header->isSectionHidden(i), i == 0);
        }
    }

    static void TestALongTextDoesNotTakeTheWholeTable()
    {
        TestTab tab;
        ShowView(tab);
        QVERIFY(tab.Open(LongLines()));
        QVERIFY(IsCapped(tab, 0));
        // A double-click on the border still fits the whole text.
        QHeaderView *const header = tab.Table()->horizontalHeader();
        const int capped = header->sectionSize(0);
        const QPoint border(header->sectionViewportPosition(0) + capped - 1, header->height() / 2);
        QTest::mouseDClick(header->viewport(), Qt::LeftButton, {}, border);
        QVERIFY(header->sectionSize(0) > tab.Table()->viewport()->width());
        // That is a width the user chose.
        const int full = header->sectionSize(0);
        QVERIFY(tab.Append(QStringLiteral("b.jsonl"), LongLines()));
        tab.session.Loader()->OpenFiles({tab.PathOf(QStringLiteral("b.jsonl"))});
        QTRY_COMPARE_WITH_TIMEOUT(tab.Model()->rowCount(), 2, TestTab::TIMEOUT_MS);
        QTRY_VERIFY(!tab.session.Source().IsActive());
        QCOMPARE(header->sectionSize(0), full);
    }

    /** A view in a tab that was never selected has no size to fit the columns to. */
    static void TestColumnsAreFittedWhenTheViewIsFirstShown()
    {
        TestTab tab;
        QVERIFY(tab.Open(LongLines()));
        ShowView(tab);
        QVERIFY(IsCapped(tab, 0));
    }

    /** A column takes its width along, so moving it chooses no width. */
    static void TestMovingAColumnChoosesNoWidth()
    {
        TestTab tab;
        ShowView(tab);
        QVERIFY(tab.Open("{\"a\":\"a rather long text\",\"b\":2,\"c\":3}\n"));
        QHeaderView *const header = tab.Table()->horizontalHeader();
        const auto *const logHeader = qobject_cast<LogHeaderView *>(header);
        QVERIFY(logHeader != nullptr);
        const QSignalSpy chosen(logHeader, &LogHeaderView::widthChosen);
        const auto center = [header](int column) {
            return QPoint(
                header->sectionViewportPosition(column) + (header->sectionSize(column) / 2), header->height() / 2
            );
        };
        const QPoint from = center(0);
        const QPoint to = center(1) + QPoint(5, 0);
        QTest::mousePress(header->viewport(), Qt::LeftButton, {}, from);
        QTest::mouseMove(header->viewport(), (from + to) / 2);
        QTest::mouseMove(header->viewport(), to);
        QTest::mouseRelease(header->viewport(), Qt::LeftButton, {}, to);
        QCOMPARE(tab.Model()->headerData(0, Qt::Horizontal).toString(), QStringLiteral("b"));
        QCOMPARE(chosen.count(), 0);
    }

    static void TestAChosenWidthStays()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        const auto restore = qScopeGuard([] { TestSettings().SetTableZoom(100); });
        TestSettings().SetTableZoom(100);
        TestTab tab(&theme);
        ShowView(tab);
        QVERIFY(tab.Append(QStringLiteral("app.log.1"), "{\"a\":1,\"b\":2,\"c\":3}\n"));
        QVERIFY(tab.Open("{\"a\":1,\"b\":2,\"c\":3}\n", QStringLiteral("app.log")));
        QTRY_COMPARE(tab.Model()->rowCount(), 2);
        QHeaderView *const header = tab.Table()->horizontalHeader();
        const int fitted = header->sectionSize(1);
        DragBorder(header, 0, 90);
        const int chosen = header->sectionSize(0);
        QVERIFY(chosen > fitted);

        // Only the chosen column keeps its width. The others are fitted to the new rows.
        QVERIFY(tab.Append(QStringLiteral("more.jsonl"), "{\"a\":1,\"b\":\"a much longer text\",\"c\":3}\n"));
        tab.session.Loader()->OpenFiles({tab.PathOf(QStringLiteral("more.jsonl"))});
        QTRY_COMPARE_WITH_TIMEOUT(tab.Model()->rowCount(), 3, TestTab::TIMEOUT_MS);
        QTRY_VERIFY(!tab.session.Source().IsActive());
        QCOMPARE(header->sectionSize(0), chosen);
        QVERIFY(header->sectionSize(1) > fitted);

        // Reading the files again brings the columns anew.
        tab.session.Loader()->UndoRotatedFiles();
        QTRY_VERIFY_WITH_TIMEOUT(!tab.session.Source().IsActive() && tab.Model()->rowCount() > 0, TestTab::TIMEOUT_MS);
        QCOMPARE(header->sectionSize(0), chosen);

        TestSettings().SetTableZoom(150);
        QTRY_VERIFY(header->sectionSize(0) > chosen);
        TestSettings().SetTableZoom(100);
        QTRY_COMPARE(header->sectionSize(0), chosen);

        tab.session.Clear();
        QVERIFY(tab.Open("{\"a\":1,\"b\":2,\"c\":3}\n", QStringLiteral("other.jsonl")));
        QVERIFY(header->sectionSize(0) < chosen);
    }

    /** The parser reads the columns while a log runs, so they stay where they are. */
    static void TestHeaderIsLockedWhileALogRuns()
    {
        TestTab tab;
        QVERIFY(tab.Follow("{\"a\":1}\n"));
        const QHeaderView *const header = tab.Table()->horizontalHeader();
        QVERIFY(!header->sectionsMovable());
        // The menu can still hide, filter and sort.
        QCOMPARE(header->contextMenuPolicy(), Qt::CustomContextMenu);
        tab.session.StopStreaming();
        QTRY_VERIFY(header->sectionsMovable());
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
