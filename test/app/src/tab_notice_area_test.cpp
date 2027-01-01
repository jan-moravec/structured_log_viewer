// Tests for TabNoticeArea: which of the notices of a tab show, and what their buttons trigger.

#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QAction>
#include <QLabel>
#include <QObject>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QToolButton>

using namespace logapp;

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class TabNoticeAreaTest : public QObject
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
        // The window runs the commands. The actions outlive the tab that refers to them.
        QAction clearFilters;
        QAction advancedFilter;
        const QSignalSpy clear(&clearFilters, &QAction::triggered);
        const QSignalSpy advanced(&advancedFilter, &QAction::triggered);
        TestTab tab;
        tab.view.SetCommands({.clearFilters = &clearFilters, .advancedFilter = &advancedFilter});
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

    static void TestStartPageCoversTheTableOnlyWhileNothingIsOpen()
    {
        TestTab tab;
        auto *const page = new QWidget();
        auto *const first = new QPushButton(page);
        page->setFocusProxy(first);
        tab.view.SetStartPage(page);
        QVERIFY(!page->isHidden());
        // The rail would have nothing to show beside the page.
        QVERIFY(tab.Table()->OverviewRail() == nullptr);

        QVERIFY(tab.Open("{\"msg\":\"one\"}\n"));
        QVERIFY(page->isHidden());
        QVERIFY(tab.Table()->OverviewRail() != nullptr);
    }

    static void TestFailureStripTriggersTheActionsOfItsButtons()
    {
        QAction open;
        const QSignalSpy triggered(&open, &QAction::triggered);
        TestTab tab;
        tab.view.SetCommands({.open = &open});
        const auto strip = [&tab] { return tab.view.findChild<QWidget *>(QStringLiteral("openFailureStrip")); };
        QVERIFY(strip() == nullptr);

        tab.session.Loader()->OpenFiles({tab.PathOf(QStringLiteral("missing.jsonl"))});
        QTRY_VERIFY(strip() != nullptr && !strip()->isHidden());
        strip()->findChild<QPushButton *>(QStringLiteral("openFailureOpenButton"))->click();
        QCOMPARE(triggered.count(), 1);

        strip()->findChild<QToolButton *>(QStringLiteral("openFailureCloseButton"))->click();
        QVERIFY(strip()->isHidden());
    }
};

QTEST_MAIN(TabNoticeAreaTest)
#include "tab_notice_area_test.moc"
