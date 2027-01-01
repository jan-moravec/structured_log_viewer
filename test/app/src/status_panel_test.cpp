/** Tests for what the status bar of a window says about the selected tab. */

#include "models/log_filter_model.hpp"
#include "models/parse_error_model.hpp"
#include "session/session_filters.hpp"
#include "session/stream_pause_scope.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "window/status_panel.hpp"

#include <loglib/config/filter_expression.hpp>

#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTest>

#include <optional>

using namespace logapp;

using namespace apptest_support;

namespace
{

loglib::FilterCondition LevelIs(const char *level)
{
    loglib::FilterCondition filter;
    filter.columnKeys = {"level"};
    filter.test = loglib::TextCondition{.match = loglib::TextMatch::Exactly, .pattern = level};
    return filter;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class StatusPanelTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] QString LabelText(const char *name) const
    {
        const auto *label = mBar->findChild<QLabel *>(QString::fromLatin1(name));
        return label == nullptr || label->isHidden() ? QString() : label->text();
    }

    [[nodiscard]] QPushButton *Button(const char *name) const
    {
        return mBar->findChild<QPushButton *>(QString::fromLatin1(name));
    }

    // The tabs come before the bar, because the panel must be gone before they are.
    std::optional<TestTab> mFirst;
    std::optional<TestTab> mSecond;
    std::optional<QStatusBar> mBar;
    StatusPanel *mPanel = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mFirst.emplace();
        mSecond.emplace();
        mBar.emplace();
        mPanel = new StatusPanel(&*mBar);
        mPanel->Bind(&mFirst->session);
    }

    void cleanup()
    {
        mBar.reset();
        mSecond.reset();
        mFirst.reset();
    }

    void TestAnEmptyTabShowsNothing()
    {
        for (const QWidget *widget : mBar->findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
        {
            QVERIFY2(widget->objectName().isEmpty() || widget->isHidden(), qPrintable(widget->objectName()));
        }
    }

    void TestTheRowsAndTheirFilterAreShown()
    {
        QVERIFY(mFirst->Open(
            R"({"level":"info"})"
            "\n"
            R"({"level":"warn"})"
            "\n"
        ));
        QCOMPARE(LabelText("rowsShownLabel"), QStringLiteral("2 lines"));
        QVERIFY(Button("clearFiltersStatusButton")->isHidden());

        mFirst->session.Filters().Set("f", {.condition = LevelIs("warn")});
        QTRY_COMPARE_WITH_TIMEOUT(LabelText("rowsShownLabel"), QStringLiteral("1 of 2 shown"), TestTab::TIMEOUT_MS);
        QVERIFY(!Button("clearFiltersStatusButton")->isHidden());

        const QSignalSpy clicked(mPanel, &StatusPanel::clearFiltersClicked);
        Button("clearFiltersStatusButton")->click();
        QCOMPARE(clicked.count(), 1);
        mFirst->session.Filters().Clear();
        QTRY_COMPARE_WITH_TIMEOUT(LabelText("rowsShownLabel"), QStringLiteral("2 lines"), TestTab::TIMEOUT_MS);
        QVERIFY(Button("clearFiltersStatusButton")->isHidden());
    }

    void TestStreamingShowsTheRowCountOnce()
    {
        QVERIFY(mFirst->Follow(
            R"({"level":"info"})"
            "\n"
            R"({"level":"warn"})"
            "\n"
        ));
        QTRY_VERIFY_WITH_TIMEOUT(
            LabelText("streamingStatusLabel").contains(QStringLiteral("2 lines")), TestTab::TIMEOUT_MS
        );
        QVERIFY(LabelText("rowsShownLabel").isEmpty());

        // Only the other label knows about a filter.
        mFirst->session.Filters().Set("f", {.condition = LevelIs("warn")});
        QTRY_COMPARE_WITH_TIMEOUT(LabelText("rowsShownLabel"), QStringLiteral("1 of 2 shown"), TestTab::TIMEOUT_MS);
        QVERIFY(!Button("clearFiltersStatusButton")->isHidden());
        mFirst->session.Filters().Clear();
        QTRY_VERIFY_WITH_TIMEOUT(LabelText("rowsShownLabel").isEmpty(), TestTab::TIMEOUT_MS);

        // The count of the stream goes away with the stream.
        mFirst->session.StopStreaming();
        QTRY_COMPARE_WITH_TIMEOUT(LabelText("rowsShownLabel"), QStringLiteral("2 lines"), TestTab::TIMEOUT_MS);
        QVERIFY(LabelText("streamingStatusLabel").isEmpty());
    }

    void TestTheSortNamesItsColumn()
    {
        QVERIFY(mFirst->Open(
            R"({"level":"info"})"
            "\n"
        ));
        QVERIFY(Button("clearSortStatusButton")->isHidden());
        mFirst->Table()->sortByColumn(0, Qt::DescendingOrder);
        QTRY_VERIFY_WITH_TIMEOUT(!Button("clearSortStatusButton")->isHidden(), TestTab::TIMEOUT_MS);
        QCOMPARE(
            Button("clearSortStatusButton")->toolTip(),
            QStringLiteral("Sorted by \"level\" (descending) - click to clear.")
        );
        mFirst->Table()->sortByColumn(-1, Qt::AscendingOrder);
        QTRY_VERIFY_WITH_TIMEOUT(Button("clearSortStatusButton")->isHidden(), TestTab::TIMEOUT_MS);
    }

    void TestALiveTailIsDescribedUntilItStops()
    {
        QVERIFY(mFirst->Follow(
            R"({"level":"info"})"
            "\n"
        ));
        QTRY_VERIFY_WITH_TIMEOUT(
            LabelText("streamingStatusLabel").startsWith(QStringLiteral("Streaming")), TestTab::TIMEOUT_MS
        );
        QVERIFY(LabelText("streamingStatusLabel").contains(QStringLiteral("since start")));

        mFirst->session.SetPaused(true);
        QTRY_VERIFY_WITH_TIMEOUT(
            LabelText("streamingStatusLabel").startsWith(QStringLiteral("Paused")), TestTab::TIMEOUT_MS
        );
        emit mFirst->Model()->rotationDetected();
        QVERIFY(LabelText("streamingStatusLabel").endsWith(QStringLiteral("rotated")));

        mFirst->session.StopStreaming();
        QTRY_VERIFY_WITH_TIMEOUT(LabelText("streamingStatusLabel").isEmpty(), TestTab::TIMEOUT_MS);
    }

    void TestTheNoticeAboutARotationGoesAfterAWhile()
    {
        QVERIFY(mFirst->Follow("{\"n\":0}\n"));
        QTRY_VERIFY_WITH_TIMEOUT(!LabelText("streamingStatusLabel").isEmpty(), TestTab::TIMEOUT_MS);

        emit mFirst->Model()->rotationDetected();
        QVERIFY(LabelText("streamingStatusLabel").endsWith(QStringLiteral("rotated")));
        QTRY_VERIFY_WITH_TIMEOUT(
            !LabelText("streamingStatusLabel").endsWith(QStringLiteral("rotated")), TestTab::TIMEOUT_MS
        );
    }

    void TestTheNoticeAboutARotationStaysWithItsTab()
    {
        QVERIFY(mFirst->Follow("{\"n\":0}\n"));
        QVERIFY(mSecond->Follow("{\"n\":0}\n"));
        emit mFirst->Model()->rotationDetected();
        QVERIFY(LabelText("streamingStatusLabel").endsWith(QStringLiteral("rotated")));

        mPanel->Bind(&mSecond->session);
        QVERIFY(!LabelText("streamingStatusLabel").endsWith(QStringLiteral("rotated")));
    }

    void TestThePauseOfAnExportIsNamed()
    {
        QVERIFY(mFirst->Follow("{\"n\":0}\n"));
        {
            const StreamPauseScope pause(mFirst->session);
            QTRY_VERIFY_WITH_TIMEOUT(
                LabelText("streamingStatusLabel").startsWith(QStringLiteral("Paused for export")), TestTab::TIMEOUT_MS
            );
            mFirst->session.SetPaused(true);
            QTRY_VERIFY_WITH_TIMEOUT(
                LabelText("streamingStatusLabel").startsWith(QStringLiteral("Paused - ")), TestTab::TIMEOUT_MS
            );
            mFirst->session.SetPaused(false);
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            LabelText("streamingStatusLabel").startsWith(QStringLiteral("Streaming")), TestTab::TIMEOUT_MS
        );
    }

    void TestOnlyTheBoundTabIsShown()
    {
        QVERIFY(mFirst->Open(
            R"({"level":"info"})"
            "\n"
        ));
        mPanel->Bind(&mSecond->session);
        QCOMPARE(LabelText("rowsShownLabel"), QString());

        mFirst->session.Filters().Set("f", {.condition = LevelIs("warn")});
        QCOMPARE(mFirst->session.FilterProxy()->rowCount(), 0);
        QCOMPARE(LabelText("rowsShownLabel"), QString());
        QVERIFY(Button("clearFiltersStatusButton")->isHidden());

        mPanel->Bind(&mFirst->session);
        QCOMPARE(LabelText("rowsShownLabel"), QStringLiteral("0 of 1 shown"));
    }

    void TestDroppedParseErrorsAreCountedSeparately()
    {
        ParseErrorModel *const errors = mFirst->session.ParseErrors();
        const std::vector<loglib::ParseError> three{{.message = "a"}, {.message = "b"}, {.message = "c"}};
        mPanel->Bind(&mFirst->session);
        QVERIFY(Button("parseErrorsStatusButton")->isHidden());
        errors->Append(QStringLiteral("Errors"), three);
        QVERIFY(!Button("parseErrorsStatusButton")->isHidden());
        QCOMPARE(Button("parseErrorsStatusButton")->text(), QStringLiteral("3 parse errors"));
        errors->Append(
            QStringLiteral("More"),
            std::vector<loglib::ParseError>(static_cast<std::size_t>(ParseErrorModel::MAX_ERRORS) - 1, {.message = "d"})
        );
        QCOMPARE(
            Button("parseErrorsStatusButton")->text(),
            QStringLiteral("%1 parse errors (+2 dropped)").arg(QLocale().toString(ParseErrorModel::MAX_ERRORS))
        );
        // Another tab has errors of its own.
        mPanel->Bind(&mSecond->session);
        QVERIFY(Button("parseErrorsStatusButton")->isHidden());
    }
};

QTEST_MAIN(StatusPanelTest)
#include "status_panel_test.moc"
