// Tests for `ColumnView`.

#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "theme/theme_control.hpp"
#include "views/column_view.hpp"
#include "views/log_header_view.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QApplication>
#include <QHeaderView>
#include <QObject>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>

#include <memory>
#include <string>

using namespace logapp;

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
class ColumnViewTest : public QObject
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

    static void TestApplyColumnVisibilityIsSafeOnEmptyModel()
    {
        // Column configuration is empty on a fresh session (no
        // load yet); the apply pass must not crash and must not
        // change any header state. This pins the "guard-and-
        // no-op" contract on an unwired session.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(*session);
        view->Columns().ApplyVisibility();
        QCOMPARE(view->TableView()->horizontalHeader()->count(), 0);
    }

    static void TestTableViewSortingEnabledAndHeaderMovableOnConstruction()
    {
        // Sorting and movable header sections are view defaults.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(*session);
        QVERIFY(view->TableView()->isSortingEnabled());
        auto *header = view->TableView()->horizontalHeader();
        QVERIFY(header != nullptr);
        QVERIFY(header->sectionsMovable());
    }

    static void TestDraggedHeaderMovesTheColumnOfTheModel()
    {
        TestTab tab;
        QVERIFY(tab.Open("{\"a\":1,\"b\":2,\"c\":3}\n"));
        tab.view.Columns().SetVisible(1, false);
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
};

QTEST_MAIN(ColumnViewTest)
#include "column_view_test.moc"
