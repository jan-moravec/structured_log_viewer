#include "models/anchor_manager.hpp"
#include "models/find_query.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "overview_rail_helpers.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "support/time_zones.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "theme/color_math.hpp"
#include "theme/theme_control.hpp"
#include "views/find_bar.hpp"
#include "views/find_record_widget.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/overview_rail_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/core/log_level.hpp>
#include <loglib/support/theme.hpp>

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QFile>
#include <QImage>
#include <QItemSelectionModel>
#include <QMetaObject>
#include <QModelIndex>
#include <QPainter>
#include <QRect>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolBar>
#include <QVariant>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <numeric>
#include <vector>

using namespace logapp;
using namespace apptest_support;

namespace
{

/** Lets a test start a layout pass and read the margins, which a view does not offer to others. */
class LayoutProbe : public LogTableView
{
public:
    using LogTableView::updateGeometries;
    using LogTableView::viewportMargins;
};

/** Opens a log of two rows in the session and waits for them. */
void OpenSmallLog(LogSession *session)
{
    static const QTemporaryDir DIRECTORY;
    const QString path = DIRECTORY.filePath(QStringLiteral("rail.jsonl"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly) && file.write("{\"n\":1}\n{\"n\":2}\n") > 0);
    file.close();
    session->Loader()->OpenFiles({path});
    QTRY_VERIFY_WITH_TIMEOUT(!session->Source().IsActive() && session->Model()->rowCount() == 2, 60000);
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class OverviewRailWidgetTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY2(logapp::InitializeTimeZones(), "Failed to initialise timezone database; see qCritical above.");
        // Route every QSettings / QStandardPaths lookup this
        // suite makes to a throw-away location. Prevents the
        // MainWindow toggle test from writing real registry keys
        // on Windows, and pins the test's org / app name so slot
        // ordering can't leak state between tests.
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("StructuredLogViewerTest"));
        QCoreApplication::setApplicationName(QStringLiteral("OverviewRailWidgetTest"));
    }

    static void init()
    {
        ResetServices();
    }

    /// Log-scaled bar width contract: an empty bucket paints
    /// nothing; a 1-row bucket still lights up a visible tick at
    /// least `MIN_BAR_WIDTH_PX` wide; a max-count bucket
    /// saturates to the full column width; and intensity is
    /// monotone non-decreasing in the row count. Pins the
    /// widget's "small bins still show" guarantee without
    /// pixel-scraping the paint output.
    static void TestLevelBarWidthIsLogScaled()
    {
        constexpr int COLUMN_WIDTH = 14;
        QCOMPARE(OverviewRailWidget::BarWidth(/*count=*/0, /*maxCount=*/100, COLUMN_WIDTH), 0);
        QCOMPARE(OverviewRailWidget::BarWidth(/*count=*/5, /*maxCount=*/0, COLUMN_WIDTH), 0);
        QCOMPARE(OverviewRailWidget::BarWidth(/*count=*/5, /*maxCount=*/100, /*columnWidth=*/0), 0);
        // 1-row bucket: log scale would give a sub-1-px bar for
        // large maxCount; the min-width clamp lifts it to 2 px.
        const int oneRow = OverviewRailWidget::BarWidth(1, 10000, COLUMN_WIDTH);
        QVERIFY2(oneRow >= 2, "1-row bucket must paint at least MIN_BAR_WIDTH_PX so sparse activity stays visible");
        QVERIFY(oneRow <= COLUMN_WIDTH);
        // Max-count bucket: intensity 1.0 -> full column width.
        QCOMPARE(OverviewRailWidget::BarWidth(10000, 10000, COLUMN_WIDTH), COLUMN_WIDTH);
        // A mid-range bucket sits strictly between the min-clamp
        // and the max fill under log scaling, so we can visually
        // distinguish "some activity" from "hot spot".
        const int mid = OverviewRailWidget::BarWidth(100, 10000, COLUMN_WIDTH);
        QVERIFY(mid > oneRow);
        QVERIFY(mid < COLUMN_WIDTH);
        // Monotone non-decreasing in count.
        int previous = 0;
        for (std::uint32_t count :
             {std::uint32_t{1},
              std::uint32_t{4},
              std::uint32_t{16},
              std::uint32_t{64},
              std::uint32_t{256},
              std::uint32_t{1024},
              std::uint32_t{4096}})
        {
            const int w = OverviewRailWidget::BarWidth(count, 4096, COLUMN_WIDTH);
            QVERIFY2(w >= previous, "bar width must be monotone non-decreasing in the bucket count");
            previous = w;
        }
    }

    /// Helper: render `widget` to a QImage and count how many
    /// pixels in the leftmost 4 px of the rail's level column
    /// differ from the widget's background colour. Reports the
    /// widget's Base colour so failing tests can log what "wash"
    /// they saw the bars blending into.
    static int CountLitLevelPixels(OverviewRailWidget *widget, QColor *outBaseColor = nullptr)
    {
        QImage image(widget->size(), QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        widget->render(&image);
        const QColor bg = widget->palette().color(QPalette::Base);
        if (outBaseColor != nullptr)
        {
            *outBaseColor = bg;
        }
        constexpr int LEVEL_COL_LEFT = 2;
        int lit = 0;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = LEVEL_COL_LEFT; x < LEVEL_COL_LEFT + 4; ++x)
            {
                if (QColor(image.pixel(x, y)).rgb() != bg.rgb())
                {
                    ++lit;
                }
            }
        }
        return lit;
    }

    /// End-to-end paint contract: rendering the widget onto a
    /// `QImage` MUST produce visible level-bar pixels (i.e. any
    /// pixel that isn't the widget's background colour) inside
    /// the level column area, once the model has non-empty
    /// buckets. Regression guard for "bars are drawn with a
    /// colour that matches the widget background" bugs.
    static void TestRailPaintsVisibleLevelBars()
    {
        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        railModel.SetBucketCount(100);

        constexpr int ROWS = 500;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(railModel);
        QVERIFY2(railModel.BucketCount() > 0, "test fixture must yield a non-zero bucket count");

        auto *widget = new OverviewRailWidget(&railModel, Services().theme, /*tableView=*/nullptr);
        widget->resize(60, 200);
        widget->show();
        QColor bg;
        const int lit = CountLitLevelPixels(widget, &bg);
        QVERIFY2(
            lit > 0,
            qPrintable(
                QStringLiteral("no level-bar pixels found (bg=%1) -- bars are painting invisibly").arg(bg.name())
            )
        );
        delete widget;
    }

    /// End-to-end integration: attach the rail through
    /// `LogTableView::AttachOverviewRail` (production wiring) and
    /// verify bars paint against the *live* geometry the widget
    /// picks under the Dark theme -- narrower than the offscreen
    /// unit tests use, so this catches regressions in the sizeHint /
    /// three-column split that only show at production widths.
    static void TestRailPaintsVisibleBarsAtProductionWidth()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestSettings().SetTheme(QStringLiteral("Dark"));

        LogTableView view;
        view.resize(1200, 700);
        view.show();
        LogModel model(Services().theme);
        view.setModel(&model);

        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        auto *widget = new OverviewRailWidget(&railModel, theme, &view);
        view.AttachOverviewRail(widget);

        QCoreApplication::processEvents();

        constexpr int ROWS = 500;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(railModel);
        QVERIFY(railModel.BucketCount() > 0);

        // The rail's width comes from its own `sizeHint` (via
        // `AttachOverviewRail`), not from a manual resize. That's
        // exactly the code path the production wiring exercises.
        QCoreApplication::processEvents();
        const int railWidth = widget->width();
        QVERIFY2(
            railWidth >= 24,
            qPrintable(QStringLiteral(
                           "rail is only %1 px wide -- narrower than the "
                           "minimum, so the level column would collapse "
                           "to a single pixel"
            )
                           .arg(railWidth))
        );

        QImage image(widget->size(), QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        widget->render(&image);

        // Sample the full content slot (single section from
        // `RAIL_UNDERLAY_INSET = 1` to the widget's right edge
        // minus that inset). The rail collapsed to a single
        // full-width section for its bin bars; match / anchor
        // overlays share the same slot.
        const QColor bg = widget->palette().color(QPalette::Base);
        constexpr int CONTENT_LEFT = 2;
        const int contentRight = std::max(CONTENT_LEFT + 4, railWidth - 1);
        int highContrastPixels = 0;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = CONTENT_LEFT; x < contentRight; ++x)
            {
                const QColor c(image.pixel(x, y));
                const int delta =
                    std::abs(c.red() - bg.red()) + std::abs(c.green() - bg.green()) + std::abs(c.blue() - bg.blue());
                if (delta >= 30)
                {
                    ++highContrastPixels;
                }
            }
        }
        QVERIFY2(
            highContrastPixels > image.height() / 4,
            qPrintable(QStringLiteral(
                           "only %1 high-contrast pixels in the content slot at production width "
                           "%2 px -- bars are not painting visibly against Base %3"
            )
                           .arg(highContrastPixels)
                           .arg(railWidth)
                           .arg(bg.name()))
        );

        view.AttachOverviewRail(nullptr);
        delete widget;
    }

    /** A bar has one segment for each level, in the chart color of the theme. */
    static void TestRailPaintsASegmentForEachLevel()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestSettings().SetTheme(QStringLiteral("Dark"));

        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        railModel.SetBucketCount(100);

        // 500 rows / 4-level cycle from `RailFixture` gives every
        // bucket a mix of Info + Warn + Error + Debug (buckets
        // large enough to span a full cycle) or a 2--3 level
        // slice of that cycle (buckets holding a fractional
        // cycle).
        constexpr int ROWS = 500;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(railModel);
        QVERIFY(railModel.BucketCount() > 0);

        auto *widget = new OverviewRailWidget(&railModel, theme, /*tableView=*/nullptr);
        widget->resize(60, 200);
        widget->show();

        QImage image(widget->size(), QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        widget->render(&image);

        QSet<QRgb> painted;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                painted.insert(image.pixel(x, y));
            }
        }
        for (const loglib::LogLevel level :
             {loglib::LogLevel::Info, loglib::LogLevel::Warn, loglib::LogLevel::Error, loglib::LogLevel::Debug})
        {
            const QColor color = theme.Style().ChartColorFor(level);
            QVERIFY2(painted.contains(color.rgb()), qPrintable(color.name()));
        }

        delete widget;
    }

    /// Rare-anomaly visibility: a bucket with 1 Fatal row and
    /// 100 Trace rows must still paint a visible slice of the
    /// Fatal background tone in that bucket's bar (via the
    /// `MIN_SEGMENT_WIDTH_PX` floor in the stacked-segment
    /// paint), so a needle-in-haystack Fatal isn't rounded away
    /// to zero pixels. Verified by streaming a hand-rolled log
    /// where every bucket is Trace-heavy except one bucket that
    /// contains a single Fatal row, then asserting the Fatal
    /// row-bg tone appears in the rendered rail.
    static void TestRareFatalPaintsAtBucketFloor()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestSettings().SetTheme(QStringLiteral("Dark"));

        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        railModel.SetBucketCount(50);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("fatal_needle.jsonl"));
        {
            std::ofstream stream(path.toStdString(), std::ios::binary);
            QVERIFY(stream.is_open());
            constexpr int ROWS = 500;
            constexpr int FATAL_ROW = 250;
            for (int i = 0; i < ROWS; ++i)
            {
                const QString level = (i == FATAL_ROW) ? QStringLiteral("fatal") : QStringLiteral("trace");
                const QString line =
                    QStringLiteral(R"({"time": "2026-01-01T00:00:00", "level": "%1", "body": "msg %2"})")
                        .arg(level)
                        .arg(i);
                stream << line.toStdString() << '\n';
            }
        }
        StreamJsonPathInto(model, path);
        WaitForBucketsChanged(railModel);
        QVERIFY(railModel.BucketCount() > 0);

        auto *widget = new OverviewRailWidget(&railModel, theme, /*tableView=*/nullptr);
        widget->resize(60, 200);
        widget->show();

        QImage image(widget->size(), QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        widget->render(&image);

        // Dark theme's chart color of Fatal must
        // be present somewhere in the rendered rail. Its
        // presence proves the 1-px severity floor keeps rare
        // anomalies visible; a regression that dropped the
        // floor for high-severity would zero the count.
        const QRgb expectedFatal = theme.Style().ChartColorFor(loglib::LogLevel::Fatal).rgb();
        int fatalPixels = 0;
        constexpr int CONTENT_LEFT = 2;
        const int contentRight = std::max(CONTENT_LEFT + 4, image.width() - 1);
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = CONTENT_LEFT; x < contentRight; ++x)
            {
                if (image.pixel(x, y) == expectedFatal)
                {
                    ++fatalPixels;
                }
            }
        }
        QVERIFY2(fatalPixels > 0, "rare Fatal (1-in-500) must paint the Fatal color at the 1-px severity floor");

        delete widget;
    }

    /** One error among many rows is drawn at least 2 pixels high and as a quarter of its bar. */
    static void TestOneErrorAmongManyRowsCanBeSeen()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestSettings().SetTheme(QStringLiteral("Light"));
        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        // As many buckets as the rail has pixels.
        constexpr int HEIGHT = 200;
        railModel.SetBucketCount(HEIGHT);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("one_error.jsonl"));
        {
            std::ofstream stream(path.toStdString(), std::ios::binary);
            constexpr int ROWS = 40'000;
            for (int i = 0; i < ROWS; ++i)
            {
                const QString level = (i == ROWS / 2) ? QStringLiteral("error") : QStringLiteral("info");
                stream << QStringLiteral(R"({"level": "%1", "n": %2})").arg(level).arg(i).toStdString() << '\n';
            }
        }
        StreamJsonPathInto(model, path);
        WaitForBucketsChanged(railModel);

        OverviewRailWidget widget(&railModel, theme, /*tableView=*/nullptr);
        widget.resize(43, HEIGHT);
        widget.show();
        const QImage image = widget.grab().toImage().convertToFormat(QImage::Format_ARGB32);
        const QRgb error = theme.Style().ChartColorFor(loglib::LogLevel::Error).rgb();
        QRect found;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                if (image.pixel(x, y) == error)
                {
                    found |= QRect(x, y, 1, 1);
                }
            }
        }
        QVERIFY2(found.height() >= 2, qPrintable(QString::number(found.height())));
        QVERIFY2(found.width() >= 5, qPrintable(QString::number(found.width())));
    }

    /// Log-weighted segment sizing: rare severities get a
    /// *visibly larger* slice than linear proportion would
    /// award. On a bucket with 99 Trace + 1 Fatal (1 % Fatal),
    /// linear shares floor the Fatal segment to 1 px (noise on
    /// a Trace-dominated rail); the `log2(count + 1)` weighting
    /// raises Fatal's share to
    /// log2(2) / (log2(100) + log2(2)) ~= 13 % of the bar --
    /// visibly readable without flipping the majority. This
    /// test uses a fixture where *every* bucket has the same
    /// 99 : 1 ratio (one Fatal every 100 rows), so the measured
    /// Fatal-to-Trace pixel ratio equals the per-bucket ratio
    /// independent of bucket count.
    static void TestSegmentSharesUseLogWeighting()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestSettings().SetTheme(QStringLiteral("Dark"));

        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        // Non-zero bucket count *before* streaming so the
        // rebuild that follows fires `bucketsChanged`.
        // `SyncBucketCountToHeight` on `widget->show()` later
        // resizes this to the widget's rail height.
        railModel.SetBucketCount(100);

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("log_weight.jsonl"));
        {
            std::ofstream stream(path.toStdString(), std::ios::binary);
            QVERIFY(stream.is_open());
            constexpr int ROWS = 5000;
            for (int i = 0; i < ROWS; ++i)
            {
                const QString level = (i % 100 == 0) ? QStringLiteral("fatal") : QStringLiteral("trace");
                const QString line =
                    QStringLiteral(R"({"time": "2026-01-01T00:00:00", "level": "%1", "body": "msg %2"})")
                        .arg(level)
                        .arg(i);
                stream << line.toStdString() << '\n';
            }
        }
        StreamJsonPathInto(model, path);
        WaitForBucketsChanged(railModel);
        QVERIFY(railModel.BucketCount() > 0);

        auto *widget = new OverviewRailWidget(&railModel, theme, /*tableView=*/nullptr);
        widget->resize(60, 200);
        widget->show();

        QImage image(widget->size(), QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        widget->render(&image);

        const QRgb fatalColor = theme.Style().ChartColorFor(loglib::LogLevel::Fatal).rgb();
        const QRgb traceColor = theme.Style().ChartColorFor(loglib::LogLevel::Trace).rgb();
        int fatalPixels = 0;
        int tracePixels = 0;
        constexpr int CONTENT_LEFT = 2;
        const int contentRight = std::max(CONTENT_LEFT + 4, image.width() - 1);
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = CONTENT_LEFT; x < contentRight; ++x)
            {
                const QRgb rgb = image.pixel(x, y);
                if (rgb == fatalColor)
                {
                    ++fatalPixels;
                }
                else if (rgb == traceColor)
                {
                    ++tracePixels;
                }
            }
        }
        qInfo() << "log-weight paint: Fatal px" << fatalPixels << "Trace px" << tracePixels;

        const int totalLevelPixels = fatalPixels + tracePixels;
        QVERIFY2(totalLevelPixels > 0, "no severity pixels found in the rendered rail");
        // Compare against the *linear-share* baseline. On a
        // 1 % rare level with a 60 px content width and the
        // 1 px severity floor, linear proportion allocates
        // Fatal ~= floor(58 * 1 / 25) + 1 = 3 px per
        // Fatal-carrying bucket. The rail spawns roughly one
        // Fatal bucket per 4 buckets (5000 rows / ~196
        // buckets ~= 25 rows / bucket, one Fatal every 100
        // rows) -- so linear ceiling is ~= 3 px * 50 buckets
        // = 150 Fatal pixels. Log-weighted shares raise Fatal
        // to ~15 % per Fatal-bucket, yielding ~450 pixels in
        // the same geometry. Assert Fatal pixels exceed 2x
        // the linear ceiling so a regression back to linear
        // fails loudly, without pinning the exact ratio (test
        // stays robust to future paint-pass tuning).
        constexpr int LINEAR_CEILING_PX = 150;
        QVERIFY2(
            fatalPixels > 2 * LINEAR_CEILING_PX,
            qPrintable(QStringLiteral(
                           "log-weighted segments must give a 1-in-100 Fatal >%1 px on this "
                           "geometry (linear would give ~%2 px); got %3 px"
            )
                           .arg(2 * LINEAR_CEILING_PX)
                           .arg(LINEAR_CEILING_PX)
                           .arg(fatalPixels))
        );
        QVERIFY2(
            tracePixels > fatalPixels,
            "log-weighted segments must keep the majority level (Trace) larger than the rare Fatal"
        );

        delete widget;
    }

    /** The strong level colors of a theme can have other text colors, and the rail follows them. */
    static void TestRailRespectsHighContrastPreference()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestSettings().SetTheme(QStringLiteral("Nord"));
        QVERIFY(theme.Style().HasLevelsHighContrast());
        TestSettings().SetHighContrastLevels(false);

        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        railModel.SetBucketCount(100);

        constexpr int ROWS = 500;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(railModel);

        auto *widget = new OverviewRailWidget(&railModel, theme, /*tableView=*/nullptr);
        widget->resize(60, 200);
        widget->show();

        const QRgb normalError = theme.Style().ChartColorFor(loglib::LogLevel::Error).rgb();

        auto countErrorTones = [&](QRgb wanted) {
            QImage image(widget->size(), QImage::Format_ARGB32);
            image.fill(Qt::transparent);
            widget->render(&image);
            int count = 0;
            constexpr int CONTENT_LEFT = 2;
            const int contentRight = std::max(CONTENT_LEFT + 4, image.width() - 1);
            for (int y = 0; y < image.height(); ++y)
            {
                for (int x = CONTENT_LEFT; x < contentRight; ++x)
                {
                    if (image.pixel(x, y) == wanted)
                    {
                        ++count;
                    }
                }
            }
            return count;
        };

        QVERIFY(countErrorTones(normalError) > 0);

        TestSettings().SetHighContrastLevels(true);
        QApplication::processEvents();
        const QRgb strongError = theme.Style().ChartColorFor(loglib::LogLevel::Error).rgb();
        QVERIFY(strongError != normalError);
        QVERIFY(countErrorTones(strongError) > 0);
        QCOMPARE(countErrorTones(normalError), 0);

        delete widget;
    }

    /// The matches of a search have the right lane to themselves, so the
    /// error bars stay visible even if every bucket has a match.
    static void TestMatchesUseOnlyTheRightLane_data()
    {
        QTest::addColumn<QString>("themeName");
        QTest::newRow("light") << QStringLiteral("Light");
        QTest::newRow("dark") << QStringLiteral("Dark");
    }

    static void TestMatchesUseOnlyTheRightLane()
    {
        QFETCH(QString, themeName);
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestSettings().SetTheme(themeName);

        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        railModel.SetBucketCount(20);

        constexpr int ROWS = 200;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(railModel);

        std::vector<int> everyRow(ROWS);
        std::iota(everyRow.begin(), everyRow.end(), 0);
        railModel.SetMatchProxyRows(everyRow);
        QVERIFY(railModel.HasMatchTicks());

        OverviewRailWidget widget(&railModel, theme, /*tableView=*/nullptr);
        widget.resize(60, 200);
        widget.show();
        QImage image(widget.size(), QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        widget.render(&image);

        const QColor base = widget.palette().color(QPalette::Base);
        const QRgb match =
            logapp::WithContrast(logapp::MatchColorsFor(base).background, base, logapp::SHAPE_CONTRAST).rgb();
        const QRgb error = theme.Style().ChartColorFor(loglib::LogLevel::Error).rgb();
        const int y = (widget.BucketTop(10) + widget.BucketTop(11)) / 2;
        int firstMatch = image.width();
        int lastError = -1;
        int matchPixels = 0;
        for (int x = 0; x < image.width(); ++x)
        {
            if (image.pixel(x, y) == match)
            {
                firstMatch = std::min(firstMatch, x);
                ++matchPixels;
            }
            if (image.pixel(x, y) == error)
            {
                lastError = x;
            }
        }
        QVERIFY(matchPixels >= 3);
        QVERIFY(matchPixels < image.width() / 2);
        QVERIFY(firstMatch > image.width() / 2);
        QVERIFY(lastError >= 0);
        QVERIFY(lastError < firstMatch - 1);
    }

    /// Same as `TestRailPaintsVisibleLevelBars` but with the real
    /// Dark theme loaded. At least one tone has to stand out from
    /// Base clearly.
    static void TestRailPaintsVisibleBarsUnderDarkTheme()
    {
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestSettings().SetTheme(QStringLiteral("Dark"));
        QCOMPARE(QString::fromStdString(theme.Active().name), QStringLiteral("Dark"));

        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        railModel.SetBucketCount(100);

        constexpr int ROWS = 500;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(railModel);

        auto *widget = new OverviewRailWidget(&railModel, theme, /*tableView=*/nullptr);
        widget->resize(60, 200);
        widget->show();

        QImage image(widget->size(), QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        widget->render(&image);

        const QColor bg = widget->palette().color(QPalette::Base);
        // Sample a vertical strip in the level column (left side of
        // the rail underlay). Log every distinct non-background
        // colour we find so a failing render tells us exactly what
        // ghost tone was used.
        constexpr int LEVEL_COL_LEFT = 2;
        QSet<QRgb> distinctColors;
        int litPixels = 0;
        int highContrastPixels = 0;
        for (int y = 0; y < image.height(); ++y)
        {
            for (int x = LEVEL_COL_LEFT; x < LEVEL_COL_LEFT + 4; ++x)
            {
                const QRgb pixel = image.pixel(x, y);
                if (QColor(pixel).rgb() == bg.rgb())
                {
                    continue;
                }
                ++litPixels;
                distinctColors.insert(pixel);
                // Perceptual delta: sum of absolute channel diffs.
                // Anything < 30 is essentially invisible on screen
                // (the eye can't resolve <10% per-channel deltas on
                // small strips at typical desktop viewing distance).
                const QColor c(pixel);
                const int delta =
                    std::abs(c.red() - bg.red()) + std::abs(c.green() - bg.green()) + std::abs(c.blue() - bg.blue());
                if (delta >= 30)
                {
                    ++highContrastPixels;
                }
            }
        }

        // Emit the colour set as a debug info so a failing test
        // shows *what* tones the rail is using.
        QStringList colorNames;
        for (const QRgb c : distinctColors)
        {
            colorNames << QColor(c).name();
        }
        qInfo() << "Dark rail bar colours found:" << colorNames << "against bg" << bg.name();
        qInfo() << "Lit pixels:" << litPixels << "  high-contrast pixels:" << highContrastPixels;

        QVERIFY2(litPixels > 0, "no level-bar pixels found under Dark theme (bars painted invisibly)");
        // At least one bucket must paint a *distinctly*
        // contrasting tone (delta >= 30).
        QVERIFY2(
            highContrastPixels > 0,
            qPrintable(QStringLiteral(
                           "Dark theme: no bar pixels contrast strongly against bg %1. Bars painted "
                           "with the chart colors are near-invisible on the widget background."
            )
                           .arg(bg.name()))
        );

        delete widget;
    }

    /// Whole-file overview contract: the rail projects the file's
    /// row range across its *entire* widget height (klogg / glogg /
    /// VS Code minimap style), not just the viewport-Y slice below
    /// the header. Pinned via `BucketTop(0)` -- the first
    /// bucket's Y must land near the top of the widget (well above
    /// the viewport's top edge) so bars fill the whole rail
    /// instead of being confined to a header-height-shifted strip.
    static void TestRailProjectsAcrossFullWidgetHeight()
    {
        LogTableView view;
        view.resize(800, 400);
        view.show();
        LogModel model(Services().theme);
        view.setModel(&model);

        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        auto *widget = new OverviewRailWidget(&railModel, Services().theme, &view);
        view.AttachOverviewRail(widget);

        // Give Qt a chance to lay out header + viewport under the
        // reserved margin so `viewport()->geometry().top()` reflects
        // the actual header height (offscreen QPA still routes the
        // layout pass).
        QCoreApplication::processEvents();

        constexpr int ROWS = 40;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(railModel);
        QVERIFY(railModel.BucketCount() > 0);

        const int viewportTop = view.viewport()->geometry().top();
        QVERIFY2(viewportTop > 0, "test needs a non-degenerate header height to be meaningful");

        // Bar for bucket 0 must sit *above* the viewport's top
        // edge in the widget's own coordinate system -- i.e., the
        // rail's row-to-Y projection spans the full widget, not
        // just the viewport-Y slice. Otherwise the rail wastes the
        // header-Y strip as empty chrome, which reads as "the rail
        // is broken -- half of it is empty".
        const int firstBucketY = widget->BucketTop(0);
        QVERIFY2(firstBucketY < viewportTop, "first bucket must sit above the viewport top (whole-file overview)");

        // Last bucket must sit near the widget bottom so the file's
        // final rows are reachable via a click at the rail's foot.
        const int lastBucketY = widget->BucketTop(railModel.BucketCount() - 1);
        QVERIFY2(lastBucketY >= viewportTop, "last bucket must be at or below the viewport top");
        QVERIFY(lastBucketY < widget->height());

        view.AttachOverviewRail(nullptr);
        delete widget;
    }

    /// Viewport indicator centring: on tall logs the visible-row
    /// Y-range naturally maps to fewer than `INDICATOR_MIN_HEIGHT_PX`
    /// rail pixels, so the widget inflates the indicator up to the
    /// minimum. That inflation must happen *around the centre* of
    /// the visible range, not by pinning the indicator's top to
    /// the visible-top's Y -- otherwise a row selected in the
    /// middle of the viewport is drawn near the top of the
    /// indicator on the rail, which reads as "current-view
    /// preview is misaligned relative to what I see in the
    /// table" (regression report). Verified by scrolling to the
    /// middle of a tall model and asserting the indicator's
    /// vertical mid-point lands on (or very close to) the Y of
    /// the middle visible row.
    static void TestViewportIndicatorCentersOnVisibleRange()
    {
        LogTableView view;
        view.resize(800, 400);
        view.show();
        LogModel model(Services().theme);
        view.setModel(&model);

        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        auto *widget = new OverviewRailWidget(&railModel, Services().theme, &view);
        view.AttachOverviewRail(widget);

        QCoreApplication::processEvents();

        // Enough rows that ~20 visible rows fall below the
        // indicator's min-height floor when projected onto the
        // rail -- i.e. the min-height inflation path *must* run.
        constexpr int ROWS = 10000;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        WaitForBucketsChanged(railModel);
        QVERIFY(railModel.BucketCount() > 0);

        // Scroll the table to somewhere in the middle so the
        // visible range is a small window well away from either
        // edge. `PositionAtCenter` centres `middleRow` in the
        // viewport (subject to Qt's scrollbar snap) -- exactly
        // the layout that used to trigger the "anchor at the
        // top of the indicator" bug.
        constexpr int MIDDLE_ROW = ROWS / 2;
        const QModelIndex midIdx = view.model()->index(MIDDLE_ROW, 0);
        QVERIFY(midIdx.isValid());
        view.scrollTo(midIdx, QAbstractItemView::PositionAtCenter);
        QCoreApplication::processEvents();

        const QRect indicator = widget->ViewportIndicatorRect();
        QVERIFY2(!indicator.isEmpty(), "viewport indicator must be non-empty when the table has rows");

        // Y coordinate on the rail where the *middle* visible row
        // projects to. If the indicator top was pinned to the
        // visible-top's Y (pre-fix behaviour), the middle-row Y
        // would land near the *top edge* of the indicator on a
        // very tall log. With centring, the middle-row Y must
        // land close to the indicator's vertical mid-point.
        // Bucket index for the middle row via the projection the
        // widget itself uses (row -> bucket = row * nBuckets /
        // rowCount). Guarded against a torn bucket count.
        const std::size_t nBuckets = railModel.BucketCount();
        QVERIFY(nBuckets > 0);
        const std::size_t midRowBucket = std::min<std::size_t>(
            nBuckets - 1, (static_cast<std::size_t>(MIDDLE_ROW) * nBuckets) / static_cast<std::size_t>(ROWS)
        );
        const int midRowY = widget->BucketTop(midRowBucket);

        const int indicatorMidY = indicator.top() + (indicator.height() / 2);
        const int misalignment = std::abs(indicatorMidY - midRowY);

        // Tolerance: half the indicator height plus one pixel of
        // rounding slack from Qt's row-to-scrollbar snapping. If
        // the fix is in place, `misalignment` is typically zero
        // or one; pre-fix the middle row landed at the indicator
        // top so `misalignment ≈ indicator.height() / 2`, far
        // above the tolerance.
        const int tolerance = 3;
        QVERIFY2(
            misalignment <= tolerance,
            qPrintable(QStringLiteral(
                           "indicator midpoint (%1) must be within %2 px of the middle visible row's "
                           "rail-Y (%3); off by %4 px. indicator=%5x%6 at (%7,%8)"
            )
                           .arg(indicatorMidY)
                           .arg(tolerance)
                           .arg(midRowY)
                           .arg(misalignment)
                           .arg(indicator.width())
                           .arg(indicator.height())
                           .arg(indicator.left())
                           .arg(indicator.top()))
        );

        view.AttachOverviewRail(nullptr);
        delete widget;
    }

    /// `sizeHint()` returns a positive DPI-fluent width and a
    /// zero preferred height (rail grows vertically to fit the
    /// hosting margin). `minimumSizeHint` never exceeds it.
    /// Default width mode is Medium (the shipped Preferences /
    /// saved default).
    static void TestWidgetSizeHintIsDpiFluent()
    {
        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, &anchors, &owner);
        const OverviewRailWidget widget(&rail, Services().theme, /*tableView=*/nullptr);
        // Ensure the widget has a valid style / font (offscreen QPA
        // still routes both). The DPI-fluent width should be > 0
        // and >= the minimum floor.
        widget.ensurePolished();
        QCOMPARE(widget.WidthMode(), OverviewRailWidthMode::Medium);
        const int width = widget.sizeHint().width();
        QVERIFY2(width > 0, "size hint width must be positive after ensurePolished");
        const int minWidth = widget.minimumSizeHint().width();
        QVERIFY(minWidth > 0);
        QVERIFY(width >= minWidth);
        // sizeHint() returns 0 height so the parent layout drives
        // vertical extent.
        QCOMPARE(widget.sizeHint().height(), 0);
    }

    /// Width modes scale the same DPI base: Medium > Narrow and
    /// Wide > Medium.
    static void TestWidthModesScaleSizeHint()
    {
        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel rail(chain.filter, &model, &anchors, &owner);
        OverviewRailWidget widget(&rail, Services().theme, /*tableView=*/nullptr);
        widget.ensurePolished();

        widget.SetWidthMode(OverviewRailWidthMode::Narrow);
        const int narrow = widget.sizeHint().width();
        widget.SetWidthMode(OverviewRailWidthMode::Medium);
        const int medium = widget.sizeHint().width();
        widget.SetWidthMode(OverviewRailWidthMode::Wide);
        const int wide = widget.sizeHint().width();

        QVERIFY2(medium > narrow, "Medium must be wider than Narrow");
        QVERIFY2(wide > medium, "Wide must be wider than Medium");
        QVERIFY(narrow >= 24);
        QVERIFY(wide <= 128);
    }

    /// Changing the width mode on an attached rail refreshes the
    /// reserved right margin so the viewport tracks sizeHint.
    static void TestWidthModeChangeRefreshesReservedMargin()
    {
        LogTableView view;
        view.resize(800, 400);
        view.show();

        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        auto *widget = new OverviewRailWidget(&railModel, Services().theme, &view);
        widget->SetWidthMode(OverviewRailWidthMode::Narrow);
        view.AttachOverviewRail(widget);
        QCoreApplication::processEvents();

        const int narrowMargin = view.ReservedRightMargin();
        QCOMPARE(narrowMargin, widget->sizeHint().width());

        widget->SetWidthMode(OverviewRailWidthMode::Wide);
        view.RefreshOverviewRailMargin();
        QCoreApplication::processEvents();

        const int wideMargin = view.ReservedRightMargin();
        QCOMPARE(wideMargin, widget->sizeHint().width());
        QVERIFY2(wideMargin > narrowMargin, "Wide mode must enlarge the reserved table margin");

        view.AttachOverviewRail(nullptr);
        delete widget;
    }

    /// Attaching a rail widget to `LogTableView` reserves a
    /// positive right margin; detaching zeroes it. The widget is
    /// reparented to the view while attached and returned to the
    /// caller on detach.
    static void TestAttachOverviewRailReservesMargin()
    {
        LayoutProbe view;
        view.resize(800, 400);
        view.show();

        // Use a QWidget with a fixed size so `sizeHint()` returns
        // a positive width — a bare QWidget's sizeHint is (-1,-1),
        // which would leave the reservation at zero. The
        // `OverviewRailWidget` in production supplies its own
        // DPI-fluent width; the test just needs any positive value.
        constexpr int RAIL_WIDTH = 16;
        auto *rail = new QWidget(nullptr);
        rail->setFixedWidth(RAIL_WIDTH);
        view.AttachOverviewRail(rail);
        QCOMPARE(view.OverviewRail(), rail);
        // Reserved right margin is JUST the rail width.
        // `QAbstractScrollArea::layoutChildren_helper` already
        // reserves `PM_ScrollBarExtent` for the vertical
        // scrollbar independently of viewport margins, so the
        // scrollbar auto-places past the rail without needing an
        // extra reservation here.
        QCOMPARE(view.ReservedRightMargin(), RAIL_WIDTH);
        QCOMPARE(rail->parent(), &view);

        // Force an `updateGeometries` pass so `QTableView`'s
        // implicit `setViewportMargins(headerW, headerH, 0, 0)`
        // gets a chance to wipe our right margin. Our override
        // must re-apply it, otherwise the rail's slot silently
        // disappears on the first row insert / column change /
        // header resize in production.
        view.updateGeometries();
        QCOMPARE(view.viewportMargins().right(), RAIL_WIDTH);

        // Geometry: the rail must sit immediately right of the
        // viewport and MUST NOT overlap the scrollbar's rect --
        // that was the "invisible rail" bug where the scrollbar
        // painted on top of the rail's rightmost pixels. The Y
        // span covers the frame from Y=0 (aligned with the top
        // of the horizontal header) down to the viewport bottom
        // so the strip reads as one continuous piece of chrome
        // from the header down to the scrollbar corner. The
        // level bars / viewport indicator themselves paint only
        // in the viewport-Y slice (`InteractiveRailRect` skips
        // the header-Y strip) so a bar for a visible row still
        // aligns horizontally with that row's table entry --
        // the header-Y strip above stays as wash chrome.
        const QRect railGeom = rail->geometry();
        const QRect vpGeom = view.viewport()->geometry();
        QCOMPARE(railGeom.left(), vpGeom.right() + 1);
        QCOMPARE(railGeom.width(), RAIL_WIDTH);
        QCOMPARE(railGeom.top(), 0);
        QCOMPARE(railGeom.bottom(), vpGeom.bottom());
        if (const QScrollBar *vsb = view.verticalScrollBar(); vsb != nullptr && vsb->isVisible())
        {
            QVERIFY2(
                railGeom.right() < vsb->geometry().left(), "rail must not overlap the vertical scrollbar's paint rect"
            );
        }

        view.AttachOverviewRail(nullptr);
        QCOMPARE(view.OverviewRail(), static_cast<QWidget *>(nullptr));
        QCOMPARE(view.ReservedRightMargin(), 0);
        // Widget survives detach (caller owns it). Delete manually.
        delete rail;
    }

    /// Regression against the bug where `QTableView::updateGeometries()`
    /// unconditionally calls `setViewportMargins(vHeaderW, hHeaderH,
    /// 0, 0)` and would silently wipe the rail's reserved slot on
    /// the next row insert / column change / header resize. Force
    /// several implicit re-layouts and assert the margin sticks
    /// each time.
    static void TestRailMarginSurvivesUpdateGeometries()
    {
        LayoutProbe view;
        view.resize(800, 400);
        view.show();

        constexpr int RAIL_WIDTH = 18;
        auto *rail = new QWidget(nullptr);
        rail->setFixedWidth(RAIL_WIDTH);
        view.AttachOverviewRail(rail);

        // Attach a small model so `updateGeometries` runs through
        // the same code paths a live table hits (columns, rows,
        // scrollbar range checks).
        LogModel model(Services().theme);
        view.setModel(&model);

        for (int i = 0; i < 5; ++i)
        {
            view.updateGeometries();
            QCOMPARE(view.viewportMargins().right(), RAIL_WIDTH);
            const QRect railGeom = rail->geometry();
            const QRect vpGeom = view.viewport()->geometry();
            QCOMPARE(railGeom.left(), vpGeom.right() + 1);
            QCOMPARE(railGeom.width(), RAIL_WIDTH);
            // Rail Y span must stay from the frame top down to
            // the viewport bottom across every implicit re-layout
            // so the strip reads as one continuous piece of
            // chrome (`InteractiveRailRect` handles the header-Y
            // skip for the bars themselves).
            QCOMPARE(railGeom.top(), 0);
            QCOMPARE(railGeom.bottom(), vpGeom.bottom());
        }

        view.AttachOverviewRail(nullptr);
        delete rail;
    }

    /// The MainWindow overview-rail toggle exists as a checkable
    /// action, defaults to on (per the ROADMAP), and toggling
    /// off attaches / detaches the widget from the table view.
    static void TestMainWindowOverviewRailToggle()
    {
        // `initTestCase` set the org / app name and enabled
        // test-mode QSettings; clear the specific key we probe
        // so a prior run doesn't seed the pref off.
        {
            QSettings &settings = TestStore();
            settings.remove(QStringLiteral("ui/showOverviewRail"));
        }

        TestWindow window;
        window.show();
        // A tab without a log has no rail.
        OpenSmallLog(window.ActiveSession());

        auto *action = window.findChild<QAction *>(QStringLiteral("actionToggleOverviewRail"));
        QVERIFY2(action != nullptr, "MainWindow must expose actionToggleOverviewRail");
        QVERIFY(action->isCheckable());
        QVERIFY2(action->isChecked(), "overview rail should be on by default (ROADMAP item 13)");

        auto *view = window.findChild<LogTableView *>();
        QVERIFY(view != nullptr);
        QVERIFY2(view->OverviewRail() != nullptr, "rail widget must attach on default-on toggle");
        QVERIFY(view->ReservedRightMargin() > 0);

        // Toggle off -- widget detaches, margin reclaimed.
        action->trigger();
        QVERIFY(!action->isChecked());
        QCOMPARE(view->OverviewRail(), static_cast<QWidget *>(nullptr));
        QCOMPARE(view->ReservedRightMargin(), 0);

        // Toggle back on -- widget re-attaches.
        action->trigger();
        QVERIFY(action->isChecked());
        QVERIFY(view->OverviewRail() != nullptr);
        QVERIFY(view->ReservedRightMargin() > 0);

        // Persisted preference reflects the current state.
        const QSettings &settings = TestStore();
        QCOMPARE(settings.value(QStringLiteral("ui/showOverviewRail")).toBool(), true);
    }

    /// The Ctrl+Shift+R shortcut fires the toggle. Confirms the
    /// shortcut is registered on the window so the discovery path
    /// (Shortcuts dialog + toolbar tooltip) matches expectations.
    static void TestMainWindowOverviewRailShortcut()
    {
        const TestWindow window;
        auto *action = window.findChild<QAction *>(QStringLiteral("actionToggleOverviewRail"));
        QVERIFY(action != nullptr);
        const QKeySequence expected(Qt::CTRL | Qt::SHIFT | Qt::Key_R);
        QCOMPARE(action->shortcut(), expected);
    }

    /// Toggling the rail off drops the underlying
    /// `OverviewRailModel`'s bucket vector so subsequent proxy
    /// signals short-circuit inside `RebuildInternal`. Toggling
    /// back on re-arms the bucket count from the widget's height
    /// (via `showEvent` -> `SyncBucketCountToHeight`).
    static void TestMainWindowOverviewRailHideDropsBuckets()
    {
        {
            QSettings &settings = TestStore();
            settings.remove(QStringLiteral("ui/showOverviewRail"));
        }
        TestWindow window;
        window.show();
        // A tab without a log has no rail.
        OpenSmallLog(window.ActiveSession());

        auto *action = window.findChild<QAction *>(QStringLiteral("actionToggleOverviewRail"));
        QVERIFY(action != nullptr);
        auto *railModel = window.findChild<OverviewRailModel *>();
        QVERIFY2(railModel != nullptr, "OverviewRailModel must be a QObject child of MainWindow");
        QVERIFY2(action->isChecked(), "rail should be on by default");
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY2 aborts on null.
        QVERIFY2(railModel->BucketCount() > 0, "model must be armed while the rail is visible");

        action->trigger();
        QVERIFY(!action->isChecked());
        QCOMPARE(railModel->BucketCount(), static_cast<std::size_t>(0));

        action->trigger();
        QVERIFY(action->isChecked());
        QVERIFY2(
            railModel->BucketCount() > 0, "re-showing the rail must re-sync the bucket count from the widget height"
        );
    }

    /// The View → Overview Rail toggle is a window preference, not
    /// a per-tab property. A new tab inherits the current state,
    /// and toggling updates every hosted tab (including inactive
    /// ones) so switching tabs does not require a second toggle.
    static void TestMainWindowOverviewRailAppliesToEveryTab()
    {
        {
            QSettings &settings = TestStore();
            settings.remove(QStringLiteral("ui/showOverviewRail"));
        }
        TestWindow window;
        window.show();
        QCoreApplication::processEvents();

        auto *action = window.findChild<QAction *>(QStringLiteral("actionToggleOverviewRail"));
        QVERIFY(action != nullptr);
        QVERIFY(action->isChecked());

        const auto railAttached = [](LogSessionView *view) {
            if (view == nullptr)
            {
                return false;
            }
            LogTableView *table = view->TableView();
            return table != nullptr && table->OverviewRail() != nullptr && table->ReservedRightMargin() > 0;
        };
        const auto railDetached = [](LogSessionView *view) {
            if (view == nullptr)
            {
                return false;
            }
            LogTableView *table = view->TableView();
            return table != nullptr && table->OverviewRail() == nullptr && table->ReservedRightMargin() == 0;
        };

        // A tab without a log has no rail.
        QVERIFY(railDetached(window.Tabs()->ViewAt(0)));
        OpenSmallLog(window.ActiveSession());
        QVERIFY2(railAttached(window.Tabs()->ViewAt(0)), "initial tab inherits default-on rail");

        window.Tabs()->AddTab();
        OpenSmallLog(window.ActiveSession());
        QCoreApplication::processEvents();
        QVERIFY2(railAttached(window.Tabs()->ViewAt(0)), "first tab keeps the rail after New Tab");
        QVERIFY2(railAttached(window.Tabs()->ViewAt(1)), "new tab must attach the rail while the window toggle is on");

        TestSettings().SetShowOverviewRail(false);
        QCoreApplication::processEvents();
        QVERIFY2(railDetached(window.Tabs()->ViewAt(0)), "hiding the rail must detach the inactive tab");
        QVERIFY2(railDetached(window.Tabs()->ViewAt(1)), "hiding the rail must detach the active tab");

        window.Tabs()->AddTab(/*select=*/false);
        OpenSmallLog(window.Tabs()->SessionAt(2));
        QVERIFY2(
            railDetached(window.Tabs()->ViewAt(2)), "a new tab must stay rail-less while the window toggle is off"
        );

        TestSettings().SetShowOverviewRail(true);
        QCoreApplication::processEvents();
        QVERIFY2(railAttached(window.Tabs()->ViewAt(0)), "showing the rail must re-attach the first tab");
        QVERIFY2(railAttached(window.Tabs()->ViewAt(1)), "showing the rail must re-attach the second tab");
        QVERIFY2(
            railAttached(window.Tabs()->ViewAt(2)), "showing the rail must attach a tab that was opened while hidden"
        );

        window.Tabs()->AddTab(/*select=*/false);
        OpenSmallLog(window.Tabs()->SessionAt(3));
        QVERIFY2(
            railAttached(window.Tabs()->ViewAt(3)), "a background New Tab must attach the rail while the toggle is on"
        );
    }

    /// Closing and reopening the find bar must restore unbiased
    /// rail ticks from cached per-bucket counts — not the capped
    /// `sortedRows` list. Pins the regression where a cache-hit
    /// debounce after `revealed` left the rail painting only the
    /// first 10 000 hits of a common needle.
    static void TestFindBarRevealRestoresUnbiasedMatchTicks()
    {
        {
            QSettings &settings = TestStore();
            settings.remove(QStringLiteral("ui/showOverviewRail"));
        }
        TestWindow window;
        window.show();
        QCoreApplication::processEvents();

        constexpr int ROWS = 40;
        const RailFixture fixture(ROWS);
        auto *model = window.ActiveSession()->Model();
        QVERIFY(model != nullptr);
        StreamJsonPathInto(*model, fixture.Path());
        QCOMPARE(window.ActiveSession()->FilterProxy()->rowCount(), ROWS);

        auto *railModel = window.findChild<OverviewRailModel *>();
        QVERIFY(railModel != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(railModel->BucketCount() > 0);

        auto *findBar = window.findChild<FindBar *>();
        QVERIFY(findBar != nullptr);
        findBar->show();
        QCoreApplication::processEvents();
        QVERIFY(findBar->isVisible());

        // "msg" matches every fixture row — spreads ticks across
        // the whole rail when bucketed correctly.
        emit window.findChild<FindRecordWidget *>()->MatchCountRequested(
            FindQuery{.text = QStringLiteral("msg"), .caseSensitive = true}
        );
        QVERIFY(railModel->HasMatchTicks());

        std::vector<uint32_t> baseline;
        baseline.reserve(railModel->BucketCount());
        uint32_t baselineTotal = 0;
        std::size_t bucketsWithTicks = 0;
        for (const auto &bucket : railModel->Buckets())
        {
            baseline.push_back(bucket.matchCount);
            baselineTotal += bucket.matchCount;
            if (bucket.matchCount > 0)
            {
                ++bucketsWithTicks;
            }
        }
        QCOMPARE(baselineTotal, static_cast<uint32_t>(ROWS));
        QVERIFY2(bucketsWithTicks > 1, "matches must span more than one bucket before close");

        // Close clears live rail ticks; cache survives.
        emit findBar->closed();
        QVERIFY2(!railModel->HasMatchTicks(), "closing find must clear rail match ticks");

        // Reveal must restore the same unbiased distribution —
        // not a top-biased strip from capped sortedRows.
        emit findBar->revealed();
        QVERIFY2(railModel->HasMatchTicks(), "revealed find must restore rail match ticks");
        QCOMPARE(railModel->BucketCount(), baseline.size());
        for (std::size_t i = 0; i < baseline.size(); ++i)
        {
            QCOMPARE(railModel->Buckets()[i].matchCount, baseline[i]);
        }
    }

    /// Resizing the rail widget past a bucket-count boundary
    /// (e.g. user drags the window taller, `SyncBucketCountToHeight`
    /// calls `SetBucketCount(newH)`) invalidates the durable
    /// `mMatchBucketCounts` — sizes disagree, so `ApplyStoredMatch-
    /// BucketCounts` no-ops and the freshly-rebuilt buckets have
    /// zero ticks. Without the `bucketsChanged` -> `PushFindMatches-
    /// ToOverviewRail` wiring in `MainWindow`, the rail would then
    /// paint an empty match strip until the next find-bar debounce
    /// (or forever, if the user isn't typing). Pins that the wire
    /// triggers a synchronous recount and re-installs ticks at the
    /// new H.
    static void TestRailResizeReinstallsFindTicksAtNewBucketCount()
    {
        {
            QSettings &settings = TestStore();
            settings.remove(QStringLiteral("ui/showOverviewRail"));
        }
        TestWindow window;
        window.show();
        QCoreApplication::processEvents();

        constexpr int ROWS = 40;
        const RailFixture fixture(ROWS);
        auto *model = window.ActiveSession()->Model();
        QVERIFY(model != nullptr);
        StreamJsonPathInto(*model, fixture.Path());
        QCOMPARE(window.ActiveSession()->FilterProxy()->rowCount(), ROWS);

        auto *railModel = window.findChild<OverviewRailModel *>();
        QVERIFY(railModel != nullptr);
        const std::size_t initialBuckets = railModel->BucketCount();
        QVERIFY(initialBuckets > 0);

        auto *findBar = window.findChild<FindBar *>();
        QVERIFY(findBar != nullptr);
        findBar->show();
        QCoreApplication::processEvents();

        // Broad needle: every row is a hit, so every bucket must
        // light up when ticks are correctly installed.
        emit window.findChild<FindRecordWidget *>()->MatchCountRequested(
            FindQuery{.text = QStringLiteral("msg"), .caseSensitive = true}
        );
        QVERIFY2(railModel->HasMatchTicks(), "broad find must light up rail ticks before resize");

        // Simulate a rail-widget height change by pushing a new
        // bucket count into the model — same call path the widget
        // takes through `SyncBucketCountToHeight`. Pick a value
        // that is provably different from `initialBuckets` so the
        // durable-counts fast path can't accidentally rescue us.
        const std::size_t newBuckets = (initialBuckets == 24) ? 48 : 24;
        railModel->SetBucketCount(newBuckets);

        // Post-condition: the `bucketsChanged` slot fires
        // synchronously (DirectConnection, same thread), the slot
        // sees size-mismatched cached counts, drops into the
        // rescan branch of `PushFindMatchesToOverviewRail`, and
        // installs fresh ticks against `newBuckets` before this
        // call returns. No event-loop pump needed.
        QCOMPARE(railModel->BucketCount(), newBuckets);
        QVERIFY2(
            railModel->HasMatchTicks(),
            "rail-resize past a bucket-count boundary must not leave ticks empty; "
            "bucketsChanged is wired to PushFindMatchesToOverviewRail's rescan branch"
        );
        // Every fixture row is a hit and there are more rows than
        // buckets, so *every* bucket should carry a tick after the
        // rescan. Pins the "unbiased distribution" property in
        // addition to plain `HasMatchTicks`.
        for (std::size_t i = 0; i < newBuckets; ++i)
        {
            QVERIFY2(railModel->Buckets()[i].matchCount > 0, "every bucket must carry a tick after resize rescan");
        }
    }

    /// A drag scrub across the rail must preserve the user's
    /// existing selection. Simulates the emit the widget sends
    /// on `mouseMoveEvent` (replaceSelection == false) and pins
    /// that `ScrollToProxyRow` doesn't clobber the caller's
    /// selection model.
    static void TestScrollToProxyRowPreservesSelectionOnDrag()
    {
        {
            QSettings &settings = TestStore();
            settings.remove(QStringLiteral("ui/showOverviewRail"));
        }
        TestWindow window;
        window.show();

        auto *view = window.findChild<LogTableView *>();
        QVERIFY(view != nullptr);

        // Populate the model so there are rows to select.
        constexpr int ROWS = 30;
        const RailFixture fixture(ROWS);
        auto *model = window.ActiveSession()->Model();
        QVERIFY(model != nullptr);
        StreamJsonPathInto(*model, fixture.Path());

        auto *proxy = window.ActiveSession()->FilterProxy();
        QVERIFY(proxy != nullptr);
        QCOMPARE(proxy->rowCount(), ROWS);

        // Seed a multi-row selection [3, 4, 5].
        auto *selection = view->selectionModel();
        QVERIFY(selection != nullptr);
        selection->clearSelection();
        for (int r = 3; r <= 5; ++r)
        {
            selection->select(proxy->index(r, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
        QCOMPARE(selection->selectedRows().size(), 3);

        // Drag scrub to row 20 -- selection should survive.
        window.ActiveView()->ScrollToProxyRow(20, /*replaceSelection=*/false);
        QCOMPARE(selection->selectedRows().size(), 3);

        // Fresh click at row 25 -- selection is replaced with
        // just that row (matches `SelectSourceRow` semantics).
        window.ActiveView()->ScrollToProxyRow(25, /*replaceSelection=*/true);
        QCOMPARE(selection->selectedRows().size(), 1);
        QCOMPARE(selection->selectedRows().front().row(), 25);
    }

    /// A rail widget destroyed through a non-`AttachOverviewRail`
    /// path silently clears the view's `QPointer`. The next
    /// geometry pass must reclaim the reserved right margin so
    /// the viewport doesn't keep a phantom gap.
    static void TestPhantomMarginResetsWhenRailDestroyed()
    {
        LogTableView view;
        view.resize(800, 400);
        view.show();

        constexpr int RAIL_WIDTH = 16;
        auto *rail = new QWidget(nullptr);
        rail->setFixedWidth(RAIL_WIDTH);
        view.AttachOverviewRail(rail);
        QVERIFY(view.ReservedRightMargin() > 0);

        // External destruction: `mOverviewRail` (QPointer) is
        // cleared silently by Qt's QObject teardown. The view
        // must notice on the next geometry pass and reclaim the
        // margin without a call to `AttachOverviewRail(nullptr)`.
        delete rail;
        QCOMPARE(view.OverviewRail(), static_cast<QWidget *>(nullptr));

        // Trigger `UpdateOverviewRailGeometry` via a resize.
        view.resize(view.width() + 10, view.height());
        // Give Qt a chance to deliver the resize event.
        QCoreApplication::processEvents();
        QCOMPARE(view.ReservedRightMargin(), 0);
    }

    /// Regression against the "resize-storm rescan" bug. A live
    /// drag-resize of the window fires a resize event per pixel
    /// of rail-height change, and each `SetBucketCount(H±1)` on
    /// the model would invalidate the durable per-bucket
    /// find-match counts and force `MainWindow`'s
    /// `bucketsChanged` -> `PushFindMatchesToOverviewRail`
    /// wiring to run a synchronous full-table find rescan --
    /// seconds of freeze on a large log with the Find bar open.
    ///
    /// The widget debounces `SyncBucketCountToHeight()` through
    /// `mBucketSyncTimer`; a burst of resize events must collapse
    /// to a single `SetBucketCount(finalH)` when the drag settles.
    static void TestResizeStormCoalescesToSingleBucketCountUpdate()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, /*anchors=*/nullptr, &owner);

        constexpr int ROWS = 40;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());

        auto *widget = new OverviewRailWidget(&railModel, Services().theme, /*tableView=*/nullptr);
        // Initial size + show fires the synchronous first-sync
        // path in `showEvent`. Subsequent resize events are what
        // this test asserts on -- they must go through the
        // debounce, not straight to `SetBucketCount`.
        widget->resize(60, 100);
        widget->show();
        QCoreApplication::processEvents();

        // Spy starts after the initial show so the baseline is
        // clean; anything the spy sees now is the response to
        // the resize burst below.
        QSignalSpy spy(&railModel, &OverviewRailModel::bucketsChanged);
        QVERIFY(spy.isValid());

        // Simulate a drag-resize storm: many resize events with
        // different heights in rapid succession. Without the
        // debounce, each one would land on the model as a
        // separate `SetBucketCount(H)` and emit `bucketsChanged`.
        constexpr int STORM_START_H = 101;
        constexpr int STORM_END_H = 130;
        for (int h = STORM_START_H; h <= STORM_END_H; ++h)
        {
            widget->resize(60, h);
        }

        // Immediately after the storm the debounce is still
        // armed; no bucket-count update has landed on the model
        // yet. `processEvents` here would let queued Qt events
        // run but must NOT let the timer fire.
        QCoreApplication::processEvents();
        QCOMPARE(spy.count(), 0);

        // Wait for the debounce interval to elapse and the
        // trailing sync to fire. Generous slack over the
        // 100 ms debounce so CI jitter doesn't flake.
        QVERIFY2(spy.wait(60000), "debounced sync must land within a comfortable slack over BUCKET_SYNC_DEBOUNCE_MS");

        // One more event-loop spin to prove no stragglers land
        // after the trailing edge (defends against a future bug
        // where the timer re-arms itself under some condition).
        QCoreApplication::processEvents();
        QCOMPARE(spy.count(), 1);

        // Bucket count reflects the *final* widget height, not
        // any of the intermediate storm values -- pins that the
        // coalesce takes the last resize's height, not an
        // arbitrary one from the middle.
        const QRect finalRail = widget->rect().adjusted(0, 2, 0, -2);
        QCOMPARE(static_cast<int>(railModel.BucketCount()), std::max(0, finalRail.height()));

        delete widget;
    }

    /// `showEvent` bypasses the resize-debounce timer so the
    /// first paint after a show sees correct bucket geometry.
    /// A toggle / tab-switch / initial appearance is a discrete
    /// user action and must feel instant; deferring it to the
    /// debounce would paint a stale (or empty) rail for up to
    /// `BUCKET_SYNC_DEBOUNCE_MS` on every show.
    static void TestShowFlushesPendingBucketSyncSynchronously()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, /*anchors=*/nullptr, &owner);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());

        auto *widget = new OverviewRailWidget(&railModel, Services().theme, /*tableView=*/nullptr);
        // Pre-show resize: `SetBucketCount` has NOT run yet
        // because `resizeEvent` before show is queued but the
        // widget's own machinery only exercises it inside the
        // show flow. Either way, this must be a hard 0 before
        // the show fires.
        widget->resize(60, 150);
        QCOMPARE(static_cast<int>(railModel.BucketCount()), 0);

        const QSignalSpy spy(&railModel, &OverviewRailModel::bucketsChanged);
        QVERIFY(spy.isValid());

        widget->show();

        // Contract: bucket count reflects the widget height
        // *before* `show()` returns. No `processEvents`, no
        // timer wait. Paint tests rely on this -- rendering
        // straight after `show()` must not see a zero-bucket
        // model.
        QVERIFY2(
            railModel.BucketCount() > 0,
            "showEvent must apply the current widget height synchronously; the "
            "resize-debounce timer is only for interactive drag-resize storms"
        );
        QCOMPARE(spy.count(), 1);

        delete widget;
    }

    /// `showEvent` cancels any pending resize-debounce so a
    /// resize-then-show sequence doesn't double-fire the sync
    /// (once synchronously in show, once when the debounced
    /// timer expires against the same H). Both would emit
    /// `bucketsChanged`, and the second is a wasted paint
    /// invalidation.
    static void TestShowCancelsPendingResizeDebounce()
    {
        LogModel model(Services().theme);
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        OverviewRailModel railModel(chain.filter, &model, /*anchors=*/nullptr, &owner);

        constexpr int ROWS = 20;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());

        auto *widget = new OverviewRailWidget(&railModel, Services().theme, /*tableView=*/nullptr);
        widget->resize(60, 100);
        widget->show();
        QCoreApplication::processEvents();

        // Hide + resize (arms the debounce) + show. If show
        // doesn't cancel the pending debounce, the timer fires
        // ~100 ms later on the same H, wasting a
        // `bucketsChanged` + repaint pass.
        widget->hide();
        widget->resize(60, 140);
        // Confirm the debounce is armed post-resize: no
        // `bucketsChanged` yet.
        const QSignalSpy spy(&railModel, &OverviewRailModel::bucketsChanged);
        QVERIFY(spy.isValid());
        widget->show();
        // Show fires exactly one emit synchronously.
        QCOMPARE(spy.count(), 1);
        // Wait long enough for a stray debounce to sneak in
        // (200 ms > 100 ms debounce) and pin that none does.
        QTest::qWait(200);
        QCOMPARE(spy.count(), 1);

        delete widget;
    }

    /// `wheelEvent` on the rail forwards to the table view's
    /// vertical scrollbar so scrolling over the rail feels like
    /// scrolling past the scrollbar. Regression: the forwarded
    /// event's *local* position must sit inside the scrollbar's
    /// rect, not the rail widget's -- `QAbstractSlider::wheelEvent`
    /// currently reads only `angleDelta`, but a style /
    /// accessibility layer that inspects position must not see
    /// rail-widget coordinates that don't correspond to anything
    /// on the scrollbar. `angleDelta` must be preserved verbatim
    /// so the scrollbar acts on the same scroll the user gave.
    static void TestWheelForwardTranslatesPositionIntoScrollbarCoords()
    {
        LogTableView view;
        view.resize(600, 400);

        LogModel model(Services().theme);
        AnchorManager anchors;
        QObject owner;
        const auto chain = BuildProxyChain(&model, &owner);
        view.setModel(chain.filter);
        view.show();
        QCoreApplication::processEvents();

        // Enough rows to force a scrollable range so the vbar
        // is realised with a positive rect.
        constexpr int ROWS = 400;
        const RailFixture fixture(ROWS);
        StreamJsonPathInto(model, fixture.Path());
        QCoreApplication::processEvents();

        QScrollBar *vbar = view.verticalScrollBar();
        QVERIFY(vbar != nullptr);
        // The scrollbar has to be realised (visible) so its
        // rect is populated; without rows the vbar range is
        // 0 and Qt hides it.
        QVERIFY2(vbar->isVisible(), "vertical scrollbar must be visible for the wheel forward test");
        const QRect vbarRect = vbar->rect();
        QVERIFY(vbarRect.width() > 0 && vbarRect.height() > 0);

        OverviewRailModel railModel(chain.filter, &model, &anchors, &owner);
        auto *widget = new OverviewRailWidget(&railModel, Services().theme, &view);
        widget->resize(30, 300);
        widget->show();
        QCoreApplication::processEvents();

        // Event filter captures wheel events landing on the
        // vbar so the test inspects the forwarded coordinates
        // without pumping the real style through.
        class WheelSpy : public QObject
        {
        public:
            QList<QPointF> localPositions;
            QList<QPoint> angleDeltas;
            bool eventFilter(QObject *watched, QEvent *event) override
            {
                if (event->type() == QEvent::Wheel)
                {
                    // `QEvent::Wheel` guarantees the dynamic
                    // type; Qt doesn't enable RTTI on `QEvent`.
                    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast)
                    auto *w = static_cast<QWheelEvent *>(event);
                    localPositions.append(w->position());
                    angleDeltas.append(w->angleDelta());
                }
                return QObject::eventFilter(watched, event);
            }
        };
        WheelSpy spy;
        vbar->installEventFilter(&spy);

        // Synthesise a wheel event at a point inside the rail
        // widget. In rail-widget coords the point is nowhere
        // near `vbar->rect()`; the wheelEvent path must
        // translate it via `vbar->mapFromGlobal` before
        // forwarding.
        const QPointF railLocal(10.0, 40.0);
        const QPoint globalPos = widget->mapToGlobal(railLocal.toPoint());
        const QPoint angleDelta(0, -120);
        QWheelEvent wheel(
            railLocal,
            QPointF(globalPos),
            QPoint(),
            angleDelta,
            Qt::NoButton,
            Qt::NoModifier,
            Qt::NoScrollPhase,
            /*inverted=*/false
        );
        QApplication::sendEvent(widget, &wheel);

        // Delta preserved verbatim -- the scrollbar sees the
        // same scroll the user gave.
        QCOMPARE(spy.angleDeltas.size(), 1);
        QCOMPARE(spy.angleDeltas.first(), angleDelta);

        // Position now sits inside the scrollbar's coordinate
        // space. The vbar's local rect is anchored at (0, 0),
        // so a translated point should fall inside the rect
        // (or at worst touch its bounds). If the widget were
        // still forwarding rail-widget coords, the point's X
        // would be far past `vbarRect.right()`.
        QCOMPARE(spy.localPositions.size(), 1);
        const QPointF forwarded = spy.localPositions.first();
        QVERIFY2(
            forwarded.x() <= static_cast<qreal>(vbarRect.width()),
            qPrintable(QStringLiteral(
                           "forwarded local X %1 must land within vbar width %2; larger value means "
                           "rail-widget coords leaked through"
            )
                           .arg(forwarded.x())
                           .arg(vbarRect.width()))
        );

        vbar->removeEventFilter(&spy);
        delete widget;
    }

    /// Rail click / scrub must disengage Follow newest. `scrollTo`
    /// is programmatic and would not fire `userScrolledAwayFromTail`
    /// on its own — without an explicit Follow off in
    /// `ScrollToProxyRow`, a live-tail batch would yank the
    /// viewport back to the tail after the user navigated away
    /// via the minimap.
    static void TestScrollToProxyRowDisengagesFollow()
    {
        {
            QSettings &settings = TestStore();
            settings.remove(QStringLiteral("ui/showOverviewRail"));
        }
        TestWindow window;
        window.show();
        QCoreApplication::processEvents();

        constexpr int ROWS = 40;
        const RailFixture fixture(ROWS);
        auto *model = window.ActiveSession()->Model();
        QVERIFY(model != nullptr);
        StreamJsonPathInto(*model, fixture.Path());

        auto *followAction = window.findChild<QAction *>(QStringLiteral("actionFollowTail"));
        QVERIFY(followAction != nullptr);
        followAction->setEnabled(true);
        followAction->setChecked(true);
        QVERIFY(followAction->isChecked());

        // Scrub path (replaceSelection == false) must also
        // disengage — exploring via drag is still browsing.
        window.ActiveView()->ScrollToProxyRow(5, /*replaceSelection=*/false);
        QVERIFY2(
            !followAction->isChecked(),
            "rail scrub must disengage Follow newest so live-tail cannot yank the viewport back"
        );

        followAction->setChecked(true);
        window.ActiveView()->ScrollToProxyRow(10, /*replaceSelection=*/true);
        QVERIFY2(
            !followAction->isChecked(),
            "rail click must disengage Follow newest so live-tail cannot yank the viewport back"
        );
    }

    /// Closing find clears rail ticks but keeps `mFindMatchCache`
    /// so a later reveal can restore without re-scanning.
    /// Toggling the overview rail off→on must NOT re-apply that
    /// cache while find is still closed — otherwise stale search
    /// ticks reappear with no active find bar.
    static void TestRailToggleDoesNotRestoreTicksWhenFindClosed()
    {
        {
            QSettings &settings = TestStore();
            settings.remove(QStringLiteral("ui/showOverviewRail"));
        }
        TestWindow window;
        window.show();
        QCoreApplication::processEvents();

        constexpr int ROWS = 40;
        const RailFixture fixture(ROWS);
        auto *model = window.ActiveSession()->Model();
        QVERIFY(model != nullptr);
        StreamJsonPathInto(*model, fixture.Path());

        auto *railModel = window.findChild<OverviewRailModel *>();
        QVERIFY(railModel != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(railModel->BucketCount() > 0);

        auto *findBar = window.findChild<FindBar *>();
        QVERIFY(findBar != nullptr);
        findBar->show();
        QCoreApplication::processEvents();
        QVERIFY(findBar->isVisible());

        emit window.findChild<FindRecordWidget *>()->MatchCountRequested(
            FindQuery{.text = QStringLiteral("msg"), .caseSensitive = true}
        );
        QVERIFY(railModel->HasMatchTicks());

        // Genuine dismissal: ticks clear, cache survives.
        emit findBar->closed();
        findBar->hide();
        QCoreApplication::processEvents();
        QVERIFY2(!railModel->HasMatchTicks(), "closing find must clear rail match ticks");

        // Rail off→on with find still closed must leave ticks empty.
        TestSettings().SetShowOverviewRail(false);
        QCoreApplication::processEvents();
        TestSettings().SetShowOverviewRail(true);
        QCoreApplication::processEvents();
        // Showing the rail can start a delayed update of the buckets.
        const auto *bucketSync = window.findChild<QTimer *>(QStringLiteral("overviewRailBucketSyncTimer"));
        QVERIFY(bucketSync != nullptr);
        QTRY_VERIFY(!bucketSync->isActive());
        QCoreApplication::processEvents();

        QVERIFY2(
            !railModel->HasMatchTicks(),
            "toggling overview rail on after find was closed must not resurrect cached match ticks"
        );
        QVERIFY2(railModel->BucketCount() > 0, "rail toggle-on must re-arm a non-zero bucket vector");
    }

    /// Wheel over the rail must attribute the scrollbar change
    /// as user-initiated so Follow newest disengages. The rail
    /// forwards via `sendEvent` to the scrollbar and bypasses
    /// `LogTableView::wheelEvent`; without
    /// `AttributeNextScrollToUser` (or a reliable
    /// `actionTriggered` path) Follow would stay engaged.
    static void TestRailWheelDisengagesFollow()
    {
        {
            QSettings &settings = TestStore();
            settings.remove(QStringLiteral("ui/showOverviewRail"));
        }
        TestWindow window;
        window.show();
        QCoreApplication::processEvents();

        constexpr int ROWS = 200;
        const RailFixture fixture(ROWS);
        auto *model = window.ActiveSession()->Model();
        QVERIFY(model != nullptr);
        StreamJsonPathInto(*model, fixture.Path());
        QCoreApplication::processEvents();

        auto *view = window.findChild<LogTableView *>();
        QVERIFY(view != nullptr);
        auto *railWidget = window.findChild<OverviewRailWidget *>();
        QVERIFY(railWidget != nullptr);
        // NOLINTNEXTLINE(clang-analyzer-core.CallAndMessage): prior QVERIFY aborts on null.
        QVERIFY(railWidget->isVisible());

        auto *followAction = window.findChild<QAction *>(QStringLiteral("actionFollowTail"));
        QVERIFY(followAction != nullptr);
        followAction->setEnabled(true);
        followAction->setChecked(true);

        QScrollBar *vbar = view->verticalScrollBar();
        QVERIFY(vbar != nullptr);
        QVERIFY(vbar->maximum() > 0);
        vbar->setValue(vbar->maximum());
        view->SetTailEdge(LogTableView::TailEdge::Bottom);
        QVERIFY(followAction->isChecked());

        const QSignalSpy awaySpy(view, &LogTableView::userScrolledAwayFromTail);
        QVERIFY(awaySpy.isValid());

        // Wheel up on the rail (negative angleDelta = scroll
        // content up / scrollbar value down from the bottom
        // tail). Must leave the tail edge and disengage Follow.
        const QPointF railLocal(10.0, 40.0);
        const QPoint globalPos = railWidget->mapToGlobal(railLocal.toPoint());
        QWheelEvent wheel(
            railLocal,
            QPointF(globalPos),
            QPoint(),
            QPoint(0, 120), // angleDelta: scroll toward older rows
            Qt::NoButton,
            Qt::NoModifier,
            Qt::NoScrollPhase,
            /*inverted=*/false
        );
        QApplication::sendEvent(railWidget, &wheel);
        QCoreApplication::processEvents();

        QVERIFY2(awaySpy.count() >= 1, "rail wheel away from tail must emit userScrolledAwayFromTail");
        QVERIFY2(!followAction->isChecked(), "rail wheel away from tail must disengage Follow newest");
    }
};

QTEST_MAIN(OverviewRailWidgetTest)
#include "overview_rail_widget_test.moc"
