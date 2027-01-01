/** Tests for the docks of a window and the actions that show and hide them. */

#include "commands/filter_controller.hpp"
#include "commands/record_details_controller.hpp"
#include "dialogs/record_details_window.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "models/histogram_model.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "window/window_docks.hpp"

#include <loglib/core/row_batch.hpp>

#include <QAction>
#include <QByteArray>
#include <QDockWidget>
#include <QMainWindow>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>

#include <optional>
#include <vector>

using namespace logapp;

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
        ResetServices();
        mTab.emplace();
        mOtherTab.emplace();
        QVERIFY(mTab->Open(LINES));
        mFiltersMenu.emplace();
        mWindow.emplace();
        auto *const filters = new FilterController(&*mFiltersMenu, new QAction(&*mWindow), Services().theme, &*mWindow);
        filters->Bind(&mTab->session);
        auto *const details = new QAction(QStringLiteral("Details"), &*mWindow);
        details->setObjectName(QStringLiteral("details"));
        details->setCheckable(true);
        mDocks = new WindowDocks(details, filters, TestSettings(), TestRemembered(), Services().theme, &*mWindow);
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
        QVERIFY(Find<RecordDetailsDock>()->isHidden());
        QVERIFY(Toggle(QStringLiteral("actionToggleParseErrors"))->isChecked());
    }

    void TestThePanelShowsTheErrorsOfTheSelectedTab()
    {
        Show();
        const std::vector<loglib::ParseError> errors = MessagesAsParseErrors({"broken"});
        auto *const dock = Find<ParseErrorsDock>();
        mOtherTab->session.ReportErrors(QStringLiteral("Other"), errors);
        QCOMPARE(dock->windowTitle(), QStringLiteral("Parse Errors"));
        QVERIFY(dock->isHidden());

        mTab->session.ReportErrors(QStringLiteral("This"), errors);
        mTab->session.ReportErrors(QStringLiteral("This"), errors);
        QCOMPARE(dock->windowTitle(), QStringLiteral("Parse Errors (2)"));
        QTRY_VERIFY(dock->isVisible());
        mDocks->Bind(&mOtherTab->session, &mOtherTab->view);
        QCOMPARE(dock->windowTitle(), QStringLiteral("Parse Errors (1)"));
        mDocks->Bind(&mTab->session, &mTab->view);
        QCOMPARE(dock->windowTitle(), QStringLiteral("Parse Errors (2)"));
    }

    void TestAFirstErrorDoesNotCoverTheHistogram()
    {
        Show();
        mDocks->ArrangeByDefault();
        auto *const errors = Find<ParseErrorsDock>();
        auto *const histogram = Find<HistogramDock>();
        mDocks->ToggleHistogram()->trigger();
        QTRY_VERIFY(!histogram->visibleRegion().isEmpty());

        mTab->session.ReportErrors(QStringLiteral("This"), MessagesAsParseErrors({"broken"}));
        QCoreApplication::processEvents();
        QVERIFY(!errors->isHidden());
        QVERIFY(mWindow->tabifiedDockWidgets(histogram).contains(errors));
        QTRY_VERIFY(!histogram->visibleRegion().isEmpty());
        QVERIFY(errors->visibleRegion().isEmpty());
        QCOMPARE(errors->windowTitle(), QStringLiteral("Parse Errors (1)"));

        mDocks->RevealParseErrors();
        QTRY_VERIFY(!errors->visibleRegion().isEmpty());
        errors->findChild<QPushButton *>(QStringLiteral("parseErrorsClear"))->click();
        QCOMPARE(errors->windowTitle(), QStringLiteral("Parse Errors"));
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
        QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{1});
        QTRY_COMPARE(mTab->Table()->model()->rowCount(), 1);
    }

    void TestRecordDetailsFollowTheSelection()
    {
        Show();
        auto *const dock = Find<RecordDetailsDock>();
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
        auto *const details = Find<RecordDetailsController>();
        details->OpenWindow(1);
        details->OpenWindow(3);
        details->OpenWindow(-1);
        QCOMPARE(mWindow->findChildren<RecordDetailsWindow *>().size(), 1);
        mDocks->Bind(nullptr, nullptr);
        details->OpenWindow(1);
        QCOMPARE(mWindow->findChildren<RecordDetailsWindow *>().size(), 1);
    }
};

QTEST_MAIN(WindowDocksTest)

#include "window_docks_test.moc"
