/** Tests for searching the selected tab from the find bar. */

#include "docks/find_dock.hpp"
#include "models/find_query.hpp"
#include "models/log_filter_model.hpp"
#include "models/overview_rail_model.hpp"
#include "test_tab.hpp"
#include "views/find_record_widget.hpp"
#include "window/find_controller.hpp"

#include <loglib/config/filter_expression.hpp>

#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QTest>

#include <optional>

using namespace apptest_support;

namespace
{

constexpr auto LINES = R"({"level":"info","msg":"one"}
{"level":"error","msg":"two"}
{"level":"info","msg":"three"}
{"level":"error","msg":"four"}
{"level":"info","msg":"five"}
)";

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class FindControllerTest : public QObject
{
    Q_OBJECT

private:
    void Search(const QString &text, bool forward = true, bool regularExpressions = false) const
    {
        emit mDock->Widget()->FindRecords(
            {.text = text, .mode = regularExpressions ? FindMode::Regex : FindMode::Text, .caseSensitive = true},
            forward
        );
    }

    void Count(const QString &text) const
    {
        emit mDock->Widget()->MatchCountRequested({.text = text, .caseSensitive = true});
    }

    [[nodiscard]] int SelectedRow() const
    {
        const QModelIndexList rows = mFirst->Table()->selectionModel()->selectedRows();
        return rows.size() == 1 ? rows.front().row() : -1;
    }

    // The tabs come before the window, because the find bar must be gone before they are.
    std::optional<TestTab> mFirst;
    std::optional<TestTab> mSecond;
    std::optional<QMainWindow> mWindow;
    FindDock *mDock = nullptr;
    FindController *mFind = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        mFirst.emplace();
        mSecond.emplace();
        QVERIFY(mFirst->Open(LINES));
        QVERIFY(mSecond->Open(LINES));
        // The views are not shown, so the rails do not set a height on their own.
        mFirst->view.OverviewRailModelPtr()->SetBucketCount(10);
        mSecond->view.OverviewRailModelPtr()->SetBucketCount(10);
        mWindow.emplace();
        mDock = new FindDock(&*mWindow);
        mWindow->addDockWidget(Qt::BottomDockWidgetArea, mDock);
        mFind = new FindController(mDock, &*mWindow);
        mFind->Bind(&mFirst->session, &mFirst->view);
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(&*mWindow));
    }

    void cleanup()
    {
        mWindow.reset();
        mSecond.reset();
        mFirst.reset();
    }

    void TestNextAndPreviousGoThroughTheMatches()
    {
        Search(QStringLiteral("error"));
        QCOMPARE(SelectedRow(), 1);
        Search(QStringLiteral("error"));
        QCOMPARE(SelectedRow(), 3);
        Search(QStringLiteral("error"), /*forward=*/false);
        QCOMPARE(SelectedRow(), 1);
        Search(QStringLiteral("^f"), /*forward=*/true, /*regularExpressions=*/true);
        QCOMPARE(SelectedRow(), 3);
        Search(QStringLiteral("not there"));
        QCOMPARE(SelectedRow(), 3);
    }

    void TestSearchKeepsToTheSelectedTab()
    {
        mFind->Bind(&mSecond->session, &mSecond->view);
        Search(QStringLiteral("error"));
        QCOMPARE(SelectedRow(), -1);
        QCOMPARE(mSecond->Table()->currentIndex().row(), 1);
        QVERIFY(!mFirst->session.FindMatchCacheState().has_value());
        QVERIFY(mSecond->session.FindMatchCacheState().has_value());
    }

    void TestMatchesAreCountedOnlyWhileTheBarIsShown()
    {
        mDock->hide();
        Count(QStringLiteral("error"));
        QVERIFY(!mFirst->session.FindMatchCacheState().has_value());
        mDock->show();
        Count(QStringLiteral("error"));
        QVERIFY(mFirst->session.FindMatchCacheState().has_value());
        QCOMPARE(mFirst->session.FindMatchCacheState()->sortedRows, (std::vector<int>{1, 3}));
        Count(QString());
        QVERIFY(!mFirst->session.FindMatchCacheState().has_value());
    }

    void TestFilterForgetsTheMatches()
    {
        Count(QStringLiteral("error"));
        QVERIFY(mFirst->session.FindMatchCacheState().has_value());
        loglib::FilterCondition filter;
        filter.columnKeys = {"msg"};
        filter.test = loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = "four"};
        mFirst->session.SetFilter("id", filter);
        QTRY_VERIFY(!mFirst->session.FindMatchCacheState().has_value());
        Count(QStringLiteral("error"));
        QCOMPARE(mFirst->session.FindMatchCacheState()->sortedRows, std::vector<int>{0});
    }

    void TestClosingTheBarRemovesTheMarksAndShowingItBringsThemBack()
    {
        const OverviewRailModel *const rail = mFirst->view.OverviewRailModelPtr();
        Count(QStringLiteral("error"));
        QVERIFY(rail->HasMatchTicks());
        mDock->close();
        QVERIFY(!rail->HasMatchTicks());
        QVERIFY(mFirst->session.FindMatchCacheState().has_value());
        mDock->RevealAndFocus();
        QVERIFY(rail->HasMatchTicks());
    }

    void TestToggleOpensFocusesAndCloses()
    {
        mDock->hide();
        QVERIFY(!mFind->HoldsFocus());
        mFind->Toggle();
        QVERIFY(mDock->isVisible());
        QTRY_VERIFY(mFind->HoldsFocus());
        mFind->Toggle();
        QVERIFY(!mDock->isVisible());
        QVERIFY(!mFind->HoldsFocus());
    }
};

QTEST_MAIN(FindControllerTest)
#include "find_controller_test.moc"
