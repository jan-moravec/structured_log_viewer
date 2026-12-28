/** Tests for the docks of a window and the actions that show and hide them. */

#include "dialogs/record_detail_window.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_detail_dock.hpp"
#include "models/histogram_model.hpp"
#include "session/log_session.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "views/log_session_view.hpp"
#include "window/filter_controller.hpp"
#include "window/record_details.hpp"
#include "window/window_docks.hpp"

#include <loglib/core/row_batch.hpp>

#include <QAction>
#include <QByteArray>
#include <QCoreApplication>
#include <QDockWidget>
#include <QMainWindow>
#include <QMenu>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>

#include <optional>
#include <vector>

using namespace apptest_support;

namespace
{

constexpr auto LINES = R"({"timestamp":"2026-01-01T00:00:00Z","n":0}
{"timestamp":"2026-01-01T00:00:01Z","n":1}
{"timestamp":"2026-01-01T00:00:02Z","n":2}
)";

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class WindowDocksTest : public QObject
{
    Q_OBJECT

private:
    template <class Dock> [[nodiscard]] Dock *Find() const
    {
        return mWindow->findChild<Dock *>();
    }

    [[nodiscard]] QAction *Toggle(const QString &name) const
    {
        return mWindow->findChild<QAction *>(name);
    }

    void Show()
    {
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(&*mWindow));
    }

    std::optional<TestTab> mTab;
    std::optional<TestTab> mOtherTab;
    std::optional<QMenu> mFiltersMenu;
    std::optional<QMainWindow> mWindow;
    WindowDocks *mDocks = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        mTab.emplace();
        mOtherTab.emplace();
        QVERIFY(mTab->Open(LINES));
        mFiltersMenu.emplace();
        mWindow.emplace();
        auto *const filters = new FilterController(&*mFiltersMenu, new QAction(&*mWindow), nullptr, &*mWindow);
        filters->Bind(&mTab->session);
        auto *const details = new QAction(QStringLiteral("Details"), &*mWindow);
        details->setObjectName(QStringLiteral("details"));
        details->setCheckable(true);
        mDocks = new WindowDocks(details, filters, TestSettings(), nullptr, &*mWindow);
        mDocks->Bind(&mTab->session, &mTab->view);
    }

    void cleanup()
    {
        mWindow.reset();
        mFiltersMenu.reset();
        mOtherTab.reset();
        mTab.reset();
    }

    void TestAnActionFollowsItsDock()
    {
        Show();
        QMenu menu;
        mDocks->AppendToggles(&menu);
        QCOMPARE(menu.actions().size(), 5);

        auto *const errors = Find<ParseErrorsDock>();
        auto *const histogram = Find<HistogramDock>();
        mWindow->tabifyDockWidget(errors, histogram);
        QAction *const toggleErrors = Toggle(QStringLiteral("actionToggleParseErrors"));
        QAction *const toggleHistogram = mDocks->ToggleHistogram();
        QVERIFY(!errors->isVisible());
        toggleErrors->trigger();
        QTRY_VERIFY(errors->isVisible());
        // The histogram covers the errors now, but both are open.
        toggleHistogram->trigger();
        QTRY_VERIFY(histogram->isVisible());
        QVERIFY(toggleErrors->isChecked());
        QVERIFY(toggleHistogram->isChecked());

        errors->close();
        QVERIFY(!toggleErrors->isChecked());
        toggleHistogram->trigger();
        QVERIFY(histogram->isHidden());
    }

    void TestALayoutWithTheFormerFindDockIsRestored()
    {
        // A saved layout can name a dock with the find bar, tabbed with the parse errors.
        auto *const former = new QDockWidget(&*mWindow);
        former->setObjectName(QStringLiteral("findDock"));
        mWindow->addDockWidget(Qt::BottomDockWidgetArea, former);
        mWindow->tabifyDockWidget(former, Find<ParseErrorsDock>());
        Show();
        former->show();
        Find<ParseErrorsDock>()->show();
        Find<HistogramDock>()->show();
        mWindow->addDockWidget(Qt::TopDockWidgetArea, Find<HistogramDock>());
        const QByteArray layout = mWindow->saveState();
        QVERIFY(!layout.isEmpty());

        cleanup();
        init();
        Show();
        QVERIFY(mWindow->restoreState(layout));
        QTRY_VERIFY(Find<ParseErrorsDock>()->isVisible());
        QVERIFY(Find<HistogramDock>()->isVisible());
        QCOMPARE(mWindow->dockWidgetArea(Find<HistogramDock>()), Qt::TopDockWidgetArea);
        QCOMPARE(mWindow->dockWidgetArea(Find<ParseErrorsDock>()), Qt::BottomDockWidgetArea);
        QVERIFY(Find<RecordDetailDock>()->isHidden());
        QVERIFY(Toggle(QStringLiteral("actionToggleParseErrors"))->isChecked());
    }

    void TestPanelsLeaveRoomForTheTable_data()
    {
        QTest::addColumn<QString>("action");
        QTest::newRow("anchors") << QStringLiteral("actionToggleAnchors");
        QTest::newRow("record details") << QStringLiteral("actionToggleRecordDetails");
        QTest::newRow("parse errors") << QStringLiteral("actionToggleParseErrors");
    }

    static void TestPanelsLeaveRoomForTheTable()
    {
        QFETCH(const QString, action);
        QSettings().remove(QStringLiteral("ui/mainWindow"));
        TestWindow window;
        window.resize(900, 600);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        window.Trigger(action.toLatin1().constData());
        QCoreApplication::processEvents();
        const int width = window.activeSessionView()->width();
        QVERIFY2(width >= 900 * 0.6, qPrintable(QString::number(width)));
    }

    /** The first width is only a start. What the user chooses comes back, also in the next window. */
    static void TestAPanelKeepsTheWidthOfTheUser()
    {
        QSettings().remove(QStringLiteral("ui/mainWindow"));
        constexpr int WIDTH = 370;
        {
            TestWindow window;
            window.resize(1200, 700);
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            auto *const anchors = window.findChild<AnchorsDock *>();
            window.Trigger("actionToggleAnchors");
            QTRY_COMPARE(anchors->width(), 1200 / 4);
            window.resizeDocks({anchors}, {WIDTH}, Qt::Horizontal);
            QTRY_COMPARE(anchors->width(), WIDTH);
            window.Trigger("actionToggleAnchors");
            window.Trigger("actionToggleAnchors");
            QTRY_COMPARE(anchors->width(), WIDTH);
            window.Trigger("actionToggleAnchors");
            window.close();
        }
        TestWindow next;
        next.show();
        QVERIFY(QTest::qWaitForWindowExposed(&next));
        auto *const anchors = next.findChild<AnchorsDock *>();
        QVERIFY(anchors->isHidden());
        next.Trigger("actionToggleAnchors");
        QCoreApplication::processEvents();
        QCOMPARE(anchors->width(), WIDTH);
        QSettings().remove(QStringLiteral("ui/mainWindow"));
    }

    void TestErrorsOfAnotherTabWaitForIt()
    {
        Show();
        const std::vector<loglib::ParseError> errors = MessagesAsParseErrors({"broken"});
        mDocks->ShowParseErrors(&mOtherTab->session, QStringLiteral("Other"), errors, {});
        auto *const dock = Find<ParseErrorsDock>();
        QCOMPARE(dock->Count(), 0);
        QVERIFY(mOtherTab->session.PendingPresentation().raiseParseErrors);
        QVERIFY(dock->isHidden());
        mDocks->ForgetParseErrors(&mOtherTab->session);

        mDocks->ShowParseErrors(&mTab->session, QStringLiteral("This"), errors, {});
        QCOMPARE(dock->Count(), 1);
        QTRY_VERIFY(dock->isVisible());
        mDocks->Bind(&mOtherTab->session, &mOtherTab->view);
        QCOMPARE(dock->Count(), 1);
        mDocks->ForgetParseErrors(&mOtherTab->session);
        QCOMPARE(dock->Count(), 0);
        mDocks->Bind(&mTab->session, &mTab->view);
        QCOMPARE(dock->Count(), 1);
    }

    void TestTheHistogramSelectsAndFilters()
    {
        auto *const dock = Find<HistogramDock>();
        dock->Model()->SetBucketSize(loglib::HistogramBucketSize::OneSecond);
        emit dock->bucketClicked(2);
        QCOMPARE(mTab->Table()->currentIndex().row(), 2);
        emit dock->anchorClicked(1);
        QCOMPARE(mTab->Table()->currentIndex().row(), 1);

        const QSignalSpy status(&mTab->session, &LogSession::statusMessage);
        emit dock->bucketClicked(99);
        QCOMPARE(status.count(), 1);

        const auto range = dock->Model()->ObservedRange();
        QVERIFY(range.has_value());
        const qint64 from = range->min.time_since_epoch().count();
        emit dock->timeRangeSelected(from, from);
        QCOMPARE(mTab->session.SimpleLeaves().size(), std::size_t{1});
        QTRY_COMPARE(mTab->Table()->model()->rowCount(), 1);
    }

    void TestRecordDetailsFollowTheSelection()
    {
        Show();
        auto *const dock = Find<RecordDetailDock>();
        mTab->Table()->selectRow(1);
        QCOMPARE(dock->CurrentSourceRow(), -1);
        // Opening the dock shows the row that is already selected.
        Toggle(QStringLiteral("details"))->trigger();
        QTRY_COMPARE(dock->CurrentSourceRow(), 1);
        mTab->Table()->selectRow(2);
        QCOMPARE(dock->CurrentSourceRow(), 2);

        dock->close();
        mTab->Table()->selectRow(0);
        QCOMPARE(dock->CurrentSourceRow(), 2);
        emit mTab->Table()->doubleClicked(mTab->Table()->currentIndex());
        QCOMPARE(dock->CurrentSourceRow(), 0);
        QTRY_VERIFY(dock->isVisible());
    }

    void TestARowGetsAWindowOfItsOwn()
    {
        auto *const details = Find<RecordDetails>();
        details->OpenWindow(1);
        details->OpenWindow(3);
        details->OpenWindow(-1);
        QCOMPARE(mWindow->findChildren<RecordDetailWindow *>().size(), 1);
        mDocks->Bind(nullptr, nullptr);
        details->OpenWindow(1);
        QCOMPARE(mWindow->findChildren<RecordDetailWindow *>().size(), 1);
    }
};

QTEST_MAIN(WindowDocksTest)

#include "window_docks_test.moc"
