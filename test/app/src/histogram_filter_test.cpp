/** Tests for the histogram of a filtered log. They use a window with docks, so that a drag sets a real filter. */

#include "commands/filter_controller.hpp"
#include "docks/histogram_dock.hpp"
#include "filter_conditions.hpp"
#include "models/anchor_manager.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "support/time_zones.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "views/histogram_widget.hpp"
#include "window/window_docks.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/query/time_histogram.hpp>

#include <QAbstractItemModel>
#include <QAbstractProxyModel>
#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QContextMenuEvent>
#include <QMainWindow>
#include <QMenu>
#include <QModelIndex>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QTest>

#include <cstddef>
#include <cstdint>
#include <optional>

using namespace logapp;

using namespace apptest_support;

namespace
{

/** Rows that are a second apart. Every fourth one is an error, starting with the second row. */
QByteArray Rows(int first, int count)
{
    QByteArray lines;
    for (int row = first; row < first + count; ++row)
    {
        lines += QStringLiteral("{\"time\":\"2026-01-01T00:%1:%2\",\"level\":\"%3\",\"n\":%4}\n")
                     .arg(row / 60, 2, 10, QLatin1Char('0'))
                     .arg(row % 60, 2, 10, QLatin1Char('0'))
                     .arg(row % 4 == 1 ? QStringLiteral("error") : QStringLiteral("info"))
                     .arg(row)
                     .toUtf8();
    }
    return lines;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class HistogramFilterTest : public QObject
{
    Q_OBJECT

private:
    static constexpr int ROWS = 60;

    /** Shows the docks of a window for the tab, with the histogram open. */
    void ShowDocks()
    {
        mFiltersMenu.emplace();
        mWindow.emplace();
        mWindow->resize(800, 500);
        auto *const filters = new FilterController(&*mFiltersMenu, new QAction(&*mWindow), Services().theme, &*mWindow);
        filters->Bind(&mTab->session);
        auto *const docks = new WindowDocks(
            new QAction(&*mWindow), filters, TestSettings(), TestRemembered(), Services().theme, &*mWindow
        );
        docks->Bind(&mTab->session, &mTab->view);
        docks->ToggleHistogram()->trigger();
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(&*mWindow));
        mModel = mWindow->findChild<HistogramDock *>()->Model();
        mWidget = mWindow->findChild<HistogramWidget *>();
    }

    void ShowHistogram()
    {
        ShowDocks();
        QTRY_VERIFY(!mModel->Index().Empty());
    }

    [[nodiscard]] int Column(const QString &name) const
    {
        const QAbstractItemModel *const model = mTab->Model();
        for (int column = 0; column < model->columnCount(); ++column)
        {
            if (model->headerData(column, Qt::Horizontal).toString() == name)
            {
                return column;
            }
        }
        return -1;
    }

    void ShowOnlyErrors()
    {
        SetFilter(&mTab->session, QStringLiteral("errors"), Column(QStringLiteral("level")), Values({"Error"}));
    }

    [[nodiscard]] int ShownRows() const
    {
        return mTab->session.FilterProxy()->rowCount();
    }

    [[nodiscard]] std::uint64_t SumOfBars() const
    {
        std::uint64_t sum = 0;
        for (const loglib::LevelBucket &bar : mModel->Bars())
        {
            sum += bar.Total();
        }
        return sum;
    }

    /** The place of a bar in the widget. Each bar is one second. */
    [[nodiscard]] QPoint PlaceOf(int bar) const
    {
        const QRect plot = mWidget->PlotRect();
        const int bars = static_cast<int>(mModel->Bars().size());
        return {plot.left() + ((((2 * bar) + 1) * plot.width()) / (2 * bars)), plot.center().y()};
    }

    void Drag(int fromBar, int toBar) const
    {
        QTest::mousePress(mWidget, Qt::LeftButton, {}, PlaceOf(fromBar));
        QTest::mouseMove(mWidget, PlaceOf(toBar));
        QTest::mouseRelease(mWidget, Qt::LeftButton, {}, PlaceOf(toBar));
    }

    /** The row of the log that is selected in the table. */
    [[nodiscard]] int CurrentLogRow() const
    {
        QModelIndex index = mTab->Table()->currentIndex();
        while (const auto *const proxy = qobject_cast<const QAbstractProxyModel *>(index.model()))
        {
            index = proxy->mapToSource(index);
        }
        return index.row();
    }

    /** The number in the newest row of the log. */
    [[nodiscard]] int LastNumber() const
    {
        const LogModel *const model = mTab->Model();
        return model->index(model->rowCount() - 1, Column(QStringLiteral("n"))).data().toInt();
    }

    std::optional<TestTab> mTab;
    std::optional<QMenu> mFiltersMenu;
    std::optional<QMainWindow> mWindow;
    HistogramModel *mModel = nullptr;
    HistogramWidget *mWidget = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
        QVERIFY(logapp::InitializeTimeZones());
    }

    void init()
    {
        ResetServices();
        mTab.emplace();
    }

    void cleanup()
    {
        mWindow.reset();
        mFiltersMenu.reset();
        mTab.reset();
    }

    void TestHistogramCountsShownRows()
    {
        QVERIFY(mTab->Open(Rows(0, ROWS)));
        ShowHistogram();
        QCOMPARE(SumOfBars(), std::uint64_t{ROWS});

        ShowOnlyErrors();
        QTRY_COMPARE(ShownRows(), ROWS / 4);
        QCOMPARE(SumOfBars(), std::uint64_t{ROWS / 4});
        for (std::size_t bar = 0; bar < mModel->Bars().size(); ++bar)
        {
            const auto &counts = mModel->Bars()[bar].counts;
            QCOMPARE(counts[static_cast<std::size_t>(loglib::LogLevel::Error)], bar % 4 == 1 ? 1U : 0U);
            QCOMPARE(counts[static_cast<std::size_t>(loglib::LogLevel::Info)], 0U);
        }

        // Sorting changes no count, and other buckets hold the same rows.
        mTab->Table()->sortByColumn(Column(QStringLiteral("n")), Qt::DescendingOrder);
        QCOMPARE(SumOfBars(), std::uint64_t{ROWS / 4});
        mModel->SetBucketSize(loglib::HistogramBucketSize::TenSeconds);
        QCOMPARE(mModel->Bars().size(), std::size_t{ROWS / 10});
        QCOMPARE(SumOfBars(), std::uint64_t{ROWS / 4});

        mTab->session.Filters().Clear();
        QTRY_COMPARE(ShownRows(), ROWS);
        QCOMPARE(SumOfBars(), std::uint64_t{ROWS});
    }

    void TestTheMenuSwitchesToAllRows()
    {
        QVERIFY(mTab->Open(Rows(0, ROWS)));
        ShowHistogram();
        ShowOnlyErrors();
        QTRY_COMPARE(ShownRows(), ROWS / 4);
        QVERIFY(mWidget->DetailsText().startsWith(QStringLiteral("15 of 60 rows, 1 s per bar")));
        const auto toggle = [this] {
            QContextMenuEvent request(QContextMenuEvent::Mouse, PlaceOf(1), mWidget->mapToGlobal(PlaceOf(1)));
            QApplication::sendEvent(mWidget, &request);
            auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            auto *const entry = menu != nullptr
                                    ? menu->findChild<QAction *>(QStringLiteral("actionHistogramCountOnlyShownRows"))
                                    : nullptr;
            if (entry != nullptr)
            {
                entry->trigger();
                menu->close();
            }
            return entry != nullptr;
        };
        QVERIFY(TestSettings().HistogramCountsOnlyShownRows());
        QVERIFY(toggle());
        QVERIFY(!TestSettings().HistogramCountsOnlyShownRows());
        QCOMPARE(SumOfBars(), std::uint64_t{ROWS});
        QVERIFY(mWidget->DetailsText().startsWith(QStringLiteral("60 rows, 1 s per bar")));
        // The table still shows only errors, so a click goes to one of them.
        mModel->SetBucketSize(loglib::HistogramBucketSize::TenSeconds);
        QTest::mouseClick(mWidget, Qt::LeftButton, {}, PlaceOf(1));
        QCOMPARE(CurrentLogRow(), 13);

        // Every window follows the setting.
        QVERIFY(toggle());
        QVERIFY(TestSettings().HistogramCountsOnlyShownRows());
        TestSettings().SetHistogramCountsOnlyShownRows(false);
        QVERIFY(!mModel->CountsOnlyShownRows());
        TestSettings().SetHistogramCountsOnlyShownRows(true);
        QVERIFY(mModel->CountsOnlyShownRows());
    }

    void TestTheCaptionSaysWhatIsCounted()
    {
        QVERIFY(mTab->Open(Rows(0, ROWS) + "{\"level\":\"error\",\"n\":60}\n{\"level\":\"info\",\"n\":61}\n"));
        ShowHistogram();
        QVERIFY2(
            mWidget->DetailsText().startsWith(QStringLiteral("62 rows, 2 without a time, 1 s per bar")),
            qPrintable(mWidget->DetailsText())
        );
        ShowOnlyErrors();
        QTRY_COMPARE(ShownRows(), (ROWS / 4) + 1);
        QVERIFY2(
            mWidget->DetailsText().startsWith(QStringLiteral("16 of 62 rows, 1 without a time, 1 s per bar")),
            qPrintable(mWidget->DetailsText())
        );

        // Two buckets share a bar when there is no room for all of them.
        HistogramWidget narrow(mModel, Services().theme);
        narrow.resize(narrow.width() - narrow.PlotRect().width() + (ROWS / 2), 100);
        QVERIFY2(narrow.DetailsText().contains(QStringLiteral(", 2 s per bar")), qPrintable(narrow.DetailsText()));
    }

    void TestHistogramExplainsWhyItIsEmpty()
    {
        QCOMPARE(
            HistogramWidget(nullptr, Services().theme).EmptyText(), QStringLiteral("Open a log to see its histogram.")
        );
        ShowDocks();
        QCOMPARE(mWidget->EmptyText(), QStringLiteral("Open a log to see its histogram."));
        QVERIFY(mWidget->DetailsText().isEmpty());

        // Open accepts only a log with rows, so load this one without it.
        QVERIFY(mTab->Append(QStringLiteral("blank.jsonl"), "\n"));
        mTab->session.Loader()->OpenFiles({mTab->PathOf(QStringLiteral("blank.jsonl"))});
        QTRY_COMPARE(mWidget->EmptyText(), QStringLiteral("This log has no rows."));

        // A live tail that has no rows yet.
        QVERIFY(mTab->Append(QStringLiteral("empty.jsonl"), {}));
        mTab->session.Loader()->OpenLiveTail(mTab->PathOf(QStringLiteral("empty.jsonl")));
        QTRY_COMPARE(mWidget->EmptyText(), QStringLiteral("Reading rows\u2026"));

        QVERIFY(mTab->Append(QStringLiteral("empty.jsonl"), "{\"n\":99,\"level\":\"info\"}\n"));
        QTRY_COMPARE(mWidget->EmptyText(), QStringLiteral("This log has no time column."));

        QVERIFY(mTab->Append(QStringLiteral("empty.jsonl"), Rows(0, ROWS)));
        QTRY_COMPARE(mTab->Model()->rowCount(), ROWS + 1);
        QTRY_VERIFY(mWidget->EmptyText().isEmpty());
        const auto showNumber = [this](double number) {
            SetFilter(
                &mTab->session,
                QStringLiteral("n"),
                Column(QStringLiteral("n")),
                loglib::NumberCondition{.min = number, .max = number}
            );
        };
        showNumber(-1);
        QTRY_COMPARE(mWidget->EmptyText(), QStringLiteral("No rows match the filter."));
        QVERIFY(mWidget->DetailsText().startsWith(QStringLiteral("0 of 61 rows, ")));
        // The first row, which has no time.
        showNumber(99);
        QTRY_COMPARE(mWidget->EmptyText(), QStringLiteral("None of these rows has a time."));
        showNumber(-1);
        QTRY_COMPARE(mWidget->EmptyText(), QStringLiteral("No rows match the filter."));
        // The axis is still there, so a drag works.
        Drag(10, 14);
        QTRY_COMPARE(mTab->session.Filters().ById().size(), std::size_t{2});
        mTab->session.Filters().Clear();
        QTRY_VERIFY(mWidget->EmptyText().isEmpty());
    }

    void TestHistogramAxisStaysWhenTheFilterChanges()
    {
        QVERIFY(mTab->Open(Rows(0, ROWS)));
        ShowHistogram();
        const auto origin = mModel->Index().Origin();
        const std::size_t bars = mModel->Bars().size();

        SetFilter(
            &mTab->session,
            QStringLiteral("late"),
            Column(QStringLiteral("n")),
            loglib::NumberCondition{.min = ROWS - 5}
        );
        QTRY_COMPARE(ShownRows(), 5);
        QCOMPARE(mModel->Index().Origin(), origin);
        QCOMPARE(mModel->Bars().size(), bars);
        QCOMPARE(mModel->Bars().front().Total(), 0U);
        QCOMPARE(mModel->Bars().back().Total(), 1U);
    }

    void TestHistogramDragCanBeRepeated()
    {
        QVERIFY(mTab->Open(Rows(0, ROWS)));
        ShowHistogram();
        Drag(10, 19);
        QTRY_COMPARE(ShownRows(), 10);
        QCOMPARE(SumOfBars(), std::uint64_t{10});

        // Outside of the first range.
        Drag(40, 44);
        QTRY_COMPARE(ShownRows(), 5);
        QCOMPARE(mModel->Bars()[10].Total(), 0U);
        QCOMPARE(mModel->Bars()[40].Total(), 1U);
        QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{1});
    }

    void TestHistogramClickSelectsAShownRow()
    {
        QVERIFY(mTab->Open(Rows(0, ROWS)));
        ShowHistogram();
        mModel->SetBucketSize(loglib::HistogramBucketSize::TenSeconds);
        ShowOnlyErrors();
        QTRY_COMPARE(ShownRows(), ROWS / 4);
        QTest::mouseClick(mWidget, Qt::LeftButton, {}, PlaceOf(1));
        // The bar begins with row 10, which the filter hides.
        QCOMPARE(CurrentLogRow(), 13);

        // The first row of the log is the last one in the table now.
        mTab->Table()->sortByColumn(Column(QStringLiteral("n")), Qt::DescendingOrder);
        QTest::mouseClick(mWidget, Qt::LeftButton, {}, PlaceOf(3));
        QCOMPARE(CurrentLogRow(), 33);
    }

    void TestAClickOnAnAnchorPrefersAShownRow()
    {
        QVERIFY(mTab->Open(Rows(0, ROWS)));
        ShowHistogram();
        mModel->SetBucketSize(loglib::HistogramBucketSize::TenSeconds);
        for (const int row : {12, 17})
        {
            mTab->session.Anchors()->SetAnchor(*mTab->Model()->Anchors().KeyOf(row), 1);
        }
        QCOMPARE(mModel->FirstAnchoredRowInBucketRange(1, 2), 12);
        ShowOnlyErrors();
        QTRY_COMPARE(ShownRows(), ROWS / 4);
        QCOMPARE(mModel->FirstAnchoredRowInBucketRange(1, 2), 17);
    }

    void TestHistogramFollowsAFilterDuringLiveTail()
    {
        TestSettings().SetRetentionLines(loglib::MIN_RETENTION_LINES);
        QVERIFY(mTab->Follow(Rows(0, 8)));
        QTRY_COMPARE(mTab->Model()->rowCount(), 8);
        ShowHistogram();
        ShowOnlyErrors();
        QTRY_COMPARE(ShownRows(), 2);
        QCOMPARE(SumOfBars(), std::uint64_t{2});

        QVERIFY(mTab->Append(QStringLiteral("tail.jsonl"), Rows(8, 40)));
        QTRY_COMPARE(mTab->Model()->rowCount(), 48);
        QTRY_COMPARE(ShownRows(), 12);
        QCOMPARE(SumOfBars(), std::uint64_t{12});

        // Only the newest rows are kept.
        constexpr int ALL_ROWS = 3000;
        QVERIFY(mTab->Append(QStringLiteral("tail.jsonl"), Rows(48, ALL_ROWS - 48)));
        QTRY_COMPARE_WITH_TIMEOUT(LastNumber(), ALL_ROWS - 1, TestTab::TIMEOUT_MS);
        QVERIFY(mTab->Model()->rowCount() < ALL_ROWS);
        QVERIFY(ShownRows() < mTab->Model()->rowCount());
        QCOMPARE(SumOfBars(), static_cast<std::uint64_t>(ShownRows()));
    }
};

QTEST_MAIN(HistogramFilterTest)

#include "histogram_filter_test.moc"
