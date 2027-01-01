// GUI tests for the histogram strip (ROADMAP item 2). Covers
// `HistogramModel` streaming updates, `HistogramWidget` click / drag
// / Esc-cancel, and `HistogramDock::closed()`.
//
// Kept in its own binary (like `apptest_queue` / `apptest_theme`)
// so the concern is runnable in isolation via `apptest_histogram`.

#include "docks/histogram_dock.hpp"
#include "models/anchor_manager.hpp"
#include "models/histogram_model.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"
#include "support/time_zones.hpp"
#include "tabs/session_opener.hpp"
#include "test_appearance.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "theme/theme_control.hpp"
#include "views/histogram_widget.hpp"
#include "window/main_window.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/query/time_histogram.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QAbstractItemModel>
#include <QAbstractProxyModel>
#include <QApplication>
#include <QCloseEvent>
#include <QColor>
#include <QContextMenuEvent>
#include <QImage>
#include <QKeyEvent>
#include <QList>
#include <QMenu>
#include <QModelIndex>
#include <QMouseEvent>
#include <QPoint>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTableView>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <span>
#include <string>
#include <utility>

using namespace logapp;

using namespace apptest_support;

namespace
{

// N rows of `{time, level, body}` JSON. Timestamps step by
// @p stepSeconds from 2026-01-01, so a 1 s rung produces exactly
// N buckets. `time` triggers `Type::Time` promotion; `level`
// triggers canonical-level promotion.
class HistogramFixture
{
public:
    explicit HistogramFixture(int rows, int stepSeconds = 1, const QString &date = QStringLiteral("2026-01-01"))
    {
        QVERIFY2(mDir.isValid(), "QTemporaryDir creation must succeed");
        mPath = mDir.filePath("histogram.jsonl");
        std::ofstream stream(mPath.toStdString(), std::ios::binary);
        QVERIFY2(stream.is_open(), "fixture must open for writing");
        static const QStringList LEVELS = {
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
        };
        for (int i = 0; i < rows; ++i)
        {
            const int totalSeconds = i * stepSeconds;
            const int hour = totalSeconds / 3600;
            const int minute = (totalSeconds / 60) % 60;
            const int second = totalSeconds % 60;
            // Time column ships parseFormats {%FT%T%Ez, %F %T%Ez,
            // %FT%T, %F %T}; no trailing "Z" form, so use %FT%T.
            const QString line = QStringLiteral(R"({"time": "%6T%1:%2:%3", "level": "%4", "body": "msg %5"})")
                                     .arg(hour, 2, 10, QChar('0'))
                                     .arg(minute, 2, 10, QChar('0'))
                                     .arg(second, 2, 10, QChar('0'))
                                     .arg(LEVELS[i % LEVELS.size()])
                                     .arg(i)
                                     .arg(date);
            stream << line.toStdString() << '\n';
        }
    }

    [[nodiscard]] QString Path() const
    {
        return mPath;
    }

private:
    QTemporaryDir mDir;
    QString mPath;
};

// Like `HistogramFixture` but `time` is emitted last with an
// integer `line_number` ahead of it. Forces `LogModel` to bubble
// Time from position 3 to 0, exercising `HistogramModel`'s
// `columnsMoved` refresh path. Pre-fix regression read
// `line_number` as microseconds and collapsed the range to 1970.
class HistogramFixtureTimeLast
{
public:
    explicit HistogramFixtureTimeLast(int rows, int stepSeconds = 1)
    {
        QVERIFY2(mDir.isValid(), "QTemporaryDir creation must succeed");
        mPath = mDir.filePath("histogram_time_last.jsonl");
        std::ofstream stream(mPath.toStdString(), std::ios::binary);
        QVERIFY2(stream.is_open(), "fixture must open for writing");
        static const QStringList LEVELS = {
            QStringLiteral("info"),
            QStringLiteral("warn"),
            QStringLiteral("error"),
            QStringLiteral("debug"),
        };
        for (int i = 0; i < rows; ++i)
        {
            const int totalSeconds = i * stepSeconds;
            const int hour = totalSeconds / 3600;
            const int minute = (totalSeconds / 60) % 60;
            const int second = totalSeconds % 60;
            const QString line =
                QStringLiteral(R"({"level": "%1", "line_number": %2, "body": "msg %3", "time": "2026-01-01T%4:%5:%6"})")
                    .arg(LEVELS[i % LEVELS.size()])
                    .arg(i)
                    .arg(i)
                    .arg(hour, 2, 10, QChar('0'))
                    .arg(minute, 2, 10, QChar('0'))
                    .arg(second, 2, 10, QChar('0'));
            stream << line.toStdString() << '\n';
        }
    }

    [[nodiscard]] QString Path() const
    {
        return mPath;
    }

private:
    QTemporaryDir mDir;
    QString mPath;
};

// Feed the JSON at @p path into @p model synchronously (mirrors
// the `main_window_test.cpp` pattern).
void StreamJsonPathInto(LogModel &model, const QString &path)
{
    QSignalSpy finishedSpy(&model, &LogModel::streamingFinished);
    QVERIFY(finishedSpy.isValid());

    auto fileSource = std::make_unique<loglib::FileLineSource>(path.toStdString());
    loglib::FileLineSource *parseSource = fileSource.get();
    const loglib::StopToken stopToken = model.BeginStreamingForSyncTest(std::move(fileSource));

    loglib::ParserOptions options;
    options.stopToken = stopToken;
    options.threads = 1;
    loglib::ParseFile(*parseSource, loglib::FormatSpec{.format = loglib::LogFormat::Json}, *model.Sink(), options);

    const bool finished = finishedSpy.count() > 0 || finishedSpy.wait(60000);
    QVERIFY2(finished, "streamingFinished must arrive within the timeout");
    model.EndStreaming(false);
}

void StreamJsonInto(LogModel &model, const HistogramFixture &fixture)
{
    StreamJsonPathInto(model, fixture.Path());
}

void StreamJsonInto(LogModel &model, const HistogramFixtureTimeLast &fixture)
{
    StreamJsonPathInto(model, fixture.Path());
}

// Wait for at least one `bucketsChanged`. The signal is coalesced
// through a 50 ms timer, so we spin instead of asserting inline.
void WaitForBucketsChanged(HistogramModel &model)
{
    QSignalSpy spy(&model, &HistogramModel::bucketsChanged);
    QVERIFY(spy.isValid());
    if (spy.count() > 0)
    {
        return;
    }
    QVERIFY2(spy.wait(60000), "bucketsChanged must arrive after streaming");
}

// Wait for at least one `anchorBucketsChanged` on a pre-attached
// spy. The signal is synchronous, so the spy must be created BEFORE
// the anchor mutation; we still spin briefly in case a coalesce
// timer is added later.
void ExpectAnchorBucketsChanged(QSignalSpy &spy)
{
    QVERIFY(spy.isValid());
    if (spy.count() > 0)
    {
        return;
    }
    QVERIFY2(spy.wait(60000), "anchorBucketsChanged must arrive after an anchor mutation");
}

// Open the file in the window and wait for
// `LogModel::streamingFinished` (mirrors the `apptest` idiom).
void OpenFixtureInMainWindow(MainWindow &window, const HistogramFixture &fixture)
{
    auto *model = window.findChild<LogModel *>();
    QVERIFY(model != nullptr);
    // `QVERIFY` in a non-slot helper only records a failure — an
    // explicit return is needed to avoid a null-deref below.
    if (model == nullptr)
    {
        return;
    }
    QSignalSpy finishedSpy(model, &LogModel::streamingFinished);
    QVERIFY(finishedSpy.isValid());
    window.Opener()->Open({fixture.Path()});
    if (finishedSpy.count() == 0)
    {
        QVERIFY2(finishedSpy.wait(60000), "streamingFinished must arrive");
    }
    QVERIFY(model->rowCount() > 0);
    // Pump once more so the coalesced `bucketsChanged` timer fires.
    QCoreApplication::processEvents();
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class HistogramDockTest : public QObject
{
    Q_OBJECT

private slots:
    /// Load the staged tzdata so windows can format histogram labels
    /// in the display zone.
    void initTestCase()
    {
        QVERIFY2(
            logapp::InitializeTimeZones(),
            "Failed to initialise timezone database; see qCritical above. The staged "
            "`tzdata/` directory must live next to the apptest binary "
            "(handled by test/app/CMakeLists.txt)."
        );
    }

    static void init()
    {
        ResetServices();
    }

    /// No time column -> empty state: no buckets, `HasTimeColumn` false.
    static void TestEmptyStateWhenNoTimeColumn()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        QVERIFY(!hm.HasTimeColumn());
        QCOMPARE(hm.TimeColumnIndex(), -1);
        QVERIFY(hm.Index().Empty());
    }

    /// Streaming a JSON fixture with a `time` field populates the
    /// bucket index and flips `HasTimeColumn` to true.
    static void TestBucketIndexPopulatesFromLogModel()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);

        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        QVERIFY(hm.HasTimeColumn());
        QCOMPARE(hm.Index().TotalRowCount(), static_cast<std::uint64_t>(30));
        QVERIFY(!hm.Index().Empty());
    }

    /// Regression: when `time` isn't the first field, `LogModel`
    /// bubbles the newly observed `Type::Time` column to position 0
    /// after `AppendBatch`. `HistogramModel`'s cached column indices
    /// must react, otherwise a rebuild reads the wrong column (e.g.
    /// `line_number` as microseconds, collapsing the range to ~1970).
    /// The fixture places `time` last with a numeric field ahead of
    /// it; the observed range must survive the bubble intact in 2026.
    static void TestTimeColumnCacheSurvivesColumnBubble()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);

        // 30 rows, 1 s apart, starting at 2026-01-01T00:00:00.
        constexpr int ROWS = 30;
        const HistogramFixtureTimeLast fixture(ROWS, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        // Time column must have been bubbled to position 0.
        QVERIFY(hm.HasTimeColumn());
        QCOMPARE(hm.TimeColumnIndex(), 0);

        QCOMPARE(hm.Index().TotalRowCount(), static_cast<std::uint64_t>(ROWS));

        // Observed range must land in 2026, not the ~1970 window you
        // get when `line_number` is read as microseconds.
        const auto range = hm.ObservedRange();
        QVERIFY2(range.has_value(), "observed range must be populated after streaming");
        constexpr std::int64_t YEAR_2026_EPOCH_US = 1'767'225'600LL * 1'000'000LL;
        const std::int64_t minUs = range->min.time_since_epoch().count();
        const std::int64_t maxUs = range->max.time_since_epoch().count();
        // The fixture has no zone, so its start is a display-zone wall clock.
        QVERIFY2(
            minUs >= logapp::LoadSystemTimeZone().LocalToUtc(YEAR_2026_EPOCH_US),
            "observed min timestamp fell before 2026 -- histogram is likely reading a non-time column"
        );
        QVERIFY(maxUs >= minUs);
        // 30 rows, 1 s apart -> span >= 29 s.
        constexpr std::int64_t ONE_SECOND_US = 1'000'000LL;
        QVERIFY(maxUs - minUs >= 29LL * ONE_SECOND_US);
    }

    /// Cached `LevelColumnIndex` mirrors `LogModel::FirstLevelColumnIndex`
    /// after streaming, and at least one canonical level lands in a
    /// bucket (catches a `LevelForRow` bug that always returns
    /// `Unknown` yet passes row-count assertions).
    static void TestLevelColumnIndexTracksLogModel()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);

        QCOMPARE(hm.LevelColumnIndex(), -1);

        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        // Fixture's canonical `level` values promote the column to
        // `Type::Level`; cached mirror must agree.
        const int expected = model.LevelColumnInfo().Index();
        QVERIFY2(expected >= 0, "fixture must produce a Type::Level column");
        QCOMPARE(hm.LevelColumnIndex(), expected);

        // Rows land in slot 0 (Unknown) when `mLevelColumnIndex < 0`,
        // so zero canonical rows means the level column isn't read.
        std::uint64_t canonicalRows = 0;
        for (const auto &bucket : hm.Index().Buckets())
        {
            for (std::size_t slot = 1; slot < bucket.counts.size(); ++slot)
            {
                canonicalRows += bucket.counts[slot];
            }
        }
        QVERIFY2(canonicalRows > 0, "at least one row must land in a canonical level slot");
    }

    /// Idle: data loaded, no hover -> details strip shows the plot
    /// summary, not hover text without a pointer on the widget.
    static void TestIdleDetailsShowsPlotSummary()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        const HistogramWidget widget(&hm, Services().theme);

        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        // No hover dispatched -> idle mode.
        const QString details = widget.DetailsText();
        QVERIFY2(details.startsWith(QStringLiteral("30 rows, 1 s per bar")), qPrintable(details));
    }

    /// Hover: pointing at a populated bar switches the details strip
    /// to the hovered-bucket format.
    static void TestHoverUpdatesDetailsLine()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);

        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        widget.resize(400, 100);

        // The fixture packs 30 rows across the width, so the widget
        // centre is guaranteed to land inside a bar.
        const QPoint centre(widget.width() / 2, widget.height() / 2);
        QMouseEvent hover(QEvent::MouseMove, centre, widget.mapToGlobal(centre), Qt::NoButton, Qt::NoButton, {});
        QApplication::sendEvent(&widget, &hover);

        const QString details = widget.DetailsText();
        // Hover format: "total:" plus at least one canonical
        // "<Level>: <count>" fragment. `CanonicalLevelName`
        // capitalises the level (e.g. "Info: 5").
        QVERIFY2(details.contains(QStringLiteral("total:")), qPrintable(details));
        QVERIFY2(
            details.contains(QStringLiteral("Info:")) || details.contains(QStringLiteral("Warn:")) ||
                details.contains(QStringLiteral("Error:")) || details.contains(QStringLiteral("Debug:")),
            qPrintable(details)
        );
        QVERIFY2(!details.contains(QStringLiteral("per bar")), "hover format must not fall back to the plot summary");

        // A follow-up move inside the same bar keeps its text.
        const QPoint nudge(centre.x() + 1, centre.y());
        QMouseEvent tinyMove(QEvent::MouseMove, nudge, widget.mapToGlobal(nudge), Qt::NoButton, Qt::NoButton, {});
        QApplication::sendEvent(&widget, &tinyMove);
        QCOMPARE(widget.DetailsText(), details);
    }

    /// `leaveEvent` resets the hover cache so the details strip
    /// snaps back to the plot summary. Without this, the readout
    /// would linger and the dedup guard would swallow the next
    /// entry over the same column.
    static void TestLeaveEventResetsDetailsToSummary()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);

        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        widget.resize(400, 100);

        const QPoint centre(widget.width() / 2, widget.height() / 2);
        QMouseEvent hover(QEvent::MouseMove, centre, widget.mapToGlobal(centre), Qt::NoButton, Qt::NoButton, {});
        QApplication::sendEvent(&widget, &hover);
        QVERIFY(!widget.DetailsText().contains(QStringLiteral("per bar")));

        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(&widget, &leave);
        QVERIFY2(widget.DetailsText().contains(QStringLiteral("per bar")), qPrintable(widget.DetailsText()));
    }

    /// A click on the widget with populated data emits
    /// `bucketClicked` with a valid in-range bucket index.
    static void TestClickEmitsBucketClicked()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);

        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        widget.resize(400, 100);
        const QSignalSpy spy(&widget, &HistogramWidget::bucketClicked);
        QVERIFY(spy.isValid());

        const QPoint centre(widget.width() / 2, widget.height() / 2);
        QMouseEvent press(
            QEvent::MouseButtonPress, centre, widget.mapToGlobal(centre), Qt::LeftButton, Qt::LeftButton, {}
        );
        QMouseEvent release(
            QEvent::MouseButtonRelease, centre, widget.mapToGlobal(centre), Qt::LeftButton, Qt::NoButton, {}
        );
        QApplication::sendEvent(&widget, &press);
        QApplication::sendEvent(&widget, &release);

        QCOMPARE(spy.count(), 1);
        const auto bucketIdx = spy.first().value(0).value<std::size_t>();
        QVERIFY(bucketIdx < hm.Index().Buckets().size());
    }

    /// Press-move-release past the drag threshold emits
    /// `timeRangeSelected` with `from <= to`.
    static void TestDragEmitsTimeRangeSelected()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);

        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        widget.resize(400, 100);
        const QSignalSpy rangeSpy(&widget, &HistogramWidget::timeRangeSelected);
        const QSignalSpy clickSpy(&widget, &HistogramWidget::bucketClicked);
        QVERIFY(rangeSpy.isValid());
        QVERIFY(clickSpy.isValid());

        const QPoint start(widget.width() / 4, widget.height() / 2);
        const QPoint middle((widget.width() * 3) / 4, widget.height() / 2);
        const QPoint end((widget.width() * 3) / 4, widget.height() / 2);
        QMouseEvent press(
            QEvent::MouseButtonPress, start, widget.mapToGlobal(start), Qt::LeftButton, Qt::LeftButton, {}
        );
        QMouseEvent move(QEvent::MouseMove, middle, widget.mapToGlobal(middle), Qt::NoButton, Qt::LeftButton, {});
        QMouseEvent release(QEvent::MouseButtonRelease, end, widget.mapToGlobal(end), Qt::LeftButton, Qt::NoButton, {});
        QApplication::sendEvent(&widget, &press);
        QApplication::sendEvent(&widget, &move);
        QApplication::sendEvent(&widget, &release);

        QCOMPARE(rangeSpy.count(), 1);
        // Drag must not also fire `bucketClicked`.
        QCOMPARE(clickSpy.count(), 0);
        const auto &args = rangeSpy.first();
        const qint64 fromUs = args.value(0).toLongLong();
        const qint64 toUs = args.value(1).toLongLong();
        QVERIFY(fromUs <= toUs);
    }

    /// Esc during a drag cancels: no `timeRangeSelected` on release,
    /// and the drag brush disappears.
    static void TestEscCancelsInProgressDrag()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);

        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        widget.resize(400, 100);
        widget.setFocus();
        const QSignalSpy rangeSpy(&widget, &HistogramWidget::timeRangeSelected);
        QVERIFY(rangeSpy.isValid());

        const QPoint start(widget.width() / 4, widget.height() / 2);
        const QPoint middle(widget.width() / 2, widget.height() / 2);
        QMouseEvent press(
            QEvent::MouseButtonPress, start, widget.mapToGlobal(start), Qt::LeftButton, Qt::LeftButton, {}
        );
        QMouseEvent move(QEvent::MouseMove, middle, widget.mapToGlobal(middle), Qt::NoButton, Qt::LeftButton, {});
        QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(&widget, &press);
        QApplication::sendEvent(&widget, &move);
        QApplication::sendEvent(&widget, &esc);

        // The drag was cancelled, so the release must not emit a range.
        QMouseEvent release(
            QEvent::MouseButtonRelease, middle, widget.mapToGlobal(middle), Qt::LeftButton, Qt::NoButton, {}
        );
        QApplication::sendEvent(&widget, &release);

        QCOMPARE(rangeSpy.count(), 0);
    }

    /// `Z` / `Shift+Z` walk the bucket rung.
    static void TestZoomKeysWalkTheLadder()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);

        // 30 s of data: auto rung is OneSecond, so Shift+Z grows it.
        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        const auto initial = hm.Index().BucketSize();
        widget.setFocus();
        QKeyEvent shiftZ(QEvent::KeyPress, Qt::Key_Z, Qt::ShiftModifier);
        QApplication::sendEvent(&widget, &shiftZ);
        QVERIFY(hm.Index().BucketSize() > initial);

        const auto coarser = hm.Index().BucketSize();
        QKeyEvent z(QEvent::KeyPress, Qt::Key_Z, Qt::NoModifier);
        QApplication::sendEvent(&widget, &z);
        QVERIFY(hm.Index().BucketSize() < coarser);
    }

    /** One error in a bar of thousands would be far less than a pixel high. */
    static void TestOneErrorIsVisibleAmongManyRows()
    {
        QTemporaryDir directory;
        const QString path = directory.filePath(QStringLiteral("one_error.jsonl"));
        {
            constexpr int ROWS = 5000;
            std::ofstream stream(path.toStdString(), std::ios::binary);
            for (int row = 0; row < ROWS; ++row)
            {
                const QString level = row == ROWS / 2 ? QStringLiteral("error") : QStringLiteral("info");
                stream << QStringLiteral(R"({"time": "2026-01-01T00:00:0%1", "level": "%2"})")
                              .arg((row * 4) / ROWS)
                              .arg(level)
                              .toStdString()
                       << '\n';
            }
        }
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        TestSettings().SetTheme(QStringLiteral("Dark"));
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        StreamJsonPathInto(model, path);
        WaitForBucketsChanged(hm);
        HistogramWidget widget(&hm, theme);
        widget.resize(400, 200);

        const QImage image = widget.grab().toImage();
        const QColor error = theme.Style().ChartColorFor(loglib::LogLevel::Error);
        QList<int> heights;
        for (int x = 0; x < image.width(); ++x)
        {
            int height = 0;
            for (int y = 0; y < image.height(); ++y)
            {
                height += image.pixelColor(x, y) == error ? 1 : 0;
            }
            if (height > 0)
            {
                heights << height;
            }
        }
        // The bar is a quarter of the width, without its outline.
        QVERIFY2(heights.size() > 80 && heights.size() <= 100, qPrintable(QString::number(heights.size())));
        QVERIFY(std::ranges::min(heights) >= 2);
        QVERIFY(std::ranges::max(heights) <= 3);
    }

    /** Bars of rows that need no attention must not outshine the errors, and the frame must not either. */
    static void TestQuietBarsAreNoStrongerThanErrors()
    {
        QTemporaryDir directory;
        const QString path = directory.filePath(QStringLiteral("quiet.jsonl"));
        {
            std::ofstream stream(path.toStdString(), std::ios::binary);
            for (int row = 0; row < 200; ++row)
            {
                stream << QStringLiteral(R"({"time": "2026-01-01T00:%1:%2", "level": "%3"})")
                              .arg(row / 60, 2, 10, QLatin1Char('0'))
                              .arg(row % 60, 2, 10, QLatin1Char('0'))
                              .arg(row % 2 == 0 ? QStringLiteral("info") : QStringLiteral("debug"))
                              .toStdString()
                       << '\n';
            }
        }
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        const ScopedAppearance appearance(theme);
        TestSettings().SetTheme(QStringLiteral("Dark"));
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        StreamJsonPathInto(model, path);
        WaitForBucketsChanged(hm);
        HistogramWidget widget(&hm, theme);
        widget.resize(400, 200);

        const QImage image = widget.grab().toImage();
        const auto luminance = [](const QColor &color) {
            return (0.2126 * color.redF()) + (0.7152 * color.greenF()) + (0.0722 * color.blueF());
        };
        const double error = luminance(theme.Style().ChartColorFor(loglib::LogLevel::Error));
        // The bottom of the widget holds a line of text, which is not part of the chart.
        constexpr int TEXT_HEIGHT = 30;
        for (int y = 0; y < image.height() - TEXT_HEIGHT; ++y)
        {
            for (int x = 0; x < image.width(); ++x)
            {
                const QColor pixel = image.pixelColor(x, y);
                QVERIFY2(
                    luminance(pixel) <= error,
                    qPrintable(QStringLiteral("%1 at %2, %3").arg(pixel.name()).arg(x).arg(y))
                );
            }
        }
    }

    static void TestDockPassesOnTheSignalsOfItsWidget()
    {
        const HistogramDock dock(Services().theme);
        auto *widget = dock.findChild<HistogramWidget *>();
        QVERIFY(widget != nullptr);
        const QSignalSpy bucketSpy(&dock, &HistogramDock::bucketClicked);
        const QSignalSpy anchorSpy(&dock, &HistogramDock::anchorClicked);
        const QSignalSpy rangeSpy(&dock, &HistogramDock::timeRangeSelected);

        emit widget->bucketClicked(3);
        emit widget->anchorClicked(7);
        emit widget->timeRangeSelected(10, 20);

        QCOMPARE(bucketSpy, QList<QVariantList>{{QVariant::fromValue(std::size_t{3})}});
        QCOMPARE(anchorSpy, QList<QVariantList>{{7}});
        QCOMPARE(rangeSpy, (QList<QVariantList>{{qint64{10}, qint64{20}}}));
    }

    static void TestCloseEmitsClosedSignal()
    {
        HistogramDock dock(Services().theme);
        const QSignalSpy closedSpy(&dock, &HistogramDock::closed);

        QCloseEvent event;
        QApplication::sendEvent(&dock, &event);

        QCOMPARE(closedSpy.count(), 1);
    }

    /// `FirstRowInBucket` returns the first source row in that
    /// bucket. With 1 s buckets stepped 1 s apart, bucket `i`
    /// contains row `i`.
    static void TestFirstRowInBucketMapsToRowIndex()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);

        const HistogramFixture fixture(10, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        // Pin the rung so this isn't racing `ApplyAutoBucketSize`.
        // `SetBucketSize` rebuilds synchronously.
        hm.SetBucketSize(loglib::HistogramBucketSize::OneSecond);

        QCOMPARE(hm.FirstRowInBucket(0), 0);
        QCOMPARE(hm.FirstRowInBucket(5), 5);
        // At least 10 buckets (fencepost may add one).
        QVERIFY(hm.Index().Buckets().size() >= 10);
    }

    /// Regression: after `SetBucketSize` pinned the rung,
    /// `ApplyAutoBucketSize` was silently vetoed and the widget's
    /// "Reset Zoom" entry became inert. `ResetBucketSizeToAuto`
    /// must drop the pin and re-pick a rung.
    static void TestResetBucketSizeToAutoDropsManualPin()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);

        // A 30 s span picks `OneSecond` on the auto ladder.
        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        const auto autoRung = hm.Index().BucketSize();
        QCOMPARE(autoRung, loglib::HistogramBucketSize::OneSecond);

        // Manually pin a coarser rung. `SetBucketSize` sets the
        // internal `mBucketSizePinned` latch, which used to make
        // the subsequent `ApplyAutoBucketSize` a no-op.
        hm.SetBucketSize(loglib::HistogramBucketSize::TenMinutes);
        QCOMPARE(hm.Index().BucketSize(), loglib::HistogramBucketSize::TenMinutes);

        // A plain `ApplyAutoBucketSize` here would be swallowed by
        // the pin. `ResetBucketSizeToAuto` explicitly drops the pin
        // first, so the rung snaps back to the auto pick.
        hm.ResetBucketSizeToAuto();
        QCOMPARE(hm.Index().BucketSize(), autoRung);

        // The pin must actually be gone: a subsequent
        // `ApplyAutoBucketSize` (streaming-side path) still has to
        // work without another explicit reset.
        hm.SetBucketSize(loglib::HistogramBucketSize::OneMinute);
        hm.ResetBucketSizeToAuto();
        QCOMPARE(hm.Index().BucketSize(), autoRung);
        hm.ApplyAutoBucketSize();
        QCOMPARE(hm.Index().BucketSize(), autoRung);
    }

    /// Regression: presses on the chrome around the bars used to
    /// anchor a click / drag. The widget now rejects presses outside
    /// `PlotRect()` so an accidental touch on the details strip
    /// can't jump the table. Chrome now lives at the *bottom* — the
    /// old top subtitle moved into the hover-readout strip.
    static void TestPressOnDetailsStripDoesNotEmitBucketClicked()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);

        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        widget.resize(400, 100);
        const QSignalSpy clickSpy(&widget, &HistogramWidget::bucketClicked);
        const QSignalSpy rangeSpy(&widget, &HistogramWidget::timeRangeSelected);
        QVERIFY(clickSpy.isValid());
        QVERIFY(rangeSpy.isValid());

        // y = height - 4 sits inside the ~18 px details strip at the
        // bottom, so this press must be rejected entirely (no drag
        // anchor, no click on release).
        const QPoint details(widget.width() / 2, widget.height() - 4);
        QMouseEvent press(
            QEvent::MouseButtonPress, details, widget.mapToGlobal(details), Qt::LeftButton, Qt::LeftButton, {}
        );
        QMouseEvent release(
            QEvent::MouseButtonRelease, details, widget.mapToGlobal(details), Qt::LeftButton, Qt::NoButton, {}
        );
        QApplication::sendEvent(&widget, &press);
        QApplication::sendEvent(&widget, &release);

        QCOMPARE(clickSpy.count(), 0);
        QCOMPARE(rangeSpy.count(), 0);

        // Sanity: a press inside the plot rect still emits a click.
        const QPoint bar(widget.width() / 2, widget.height() / 2);
        QMouseEvent barPress(
            QEvent::MouseButtonPress, bar, widget.mapToGlobal(bar), Qt::LeftButton, Qt::LeftButton, {}
        );
        QMouseEvent barRelease(
            QEvent::MouseButtonRelease, bar, widget.mapToGlobal(bar), Qt::LeftButton, Qt::NoButton, {}
        );
        QApplication::sendEvent(&widget, &barPress);
        QApplication::sendEvent(&widget, &barRelease);
        QCOMPARE(clickSpy.count(), 1);
    }

    /** Another log in the tab, or a stream that drops rows, removes the bar. The keys must not act on another one. */
    static void TestAChosenBarThatIsGoneIsNotReplacedByAnother()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);
        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        widget.resize(400, 100);
        widget.show();
        widget.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&widget));
        widget.setFocus();
        const QSignalSpy clicks(&widget, &HistogramWidget::bucketClicked);
        QTest::keyClick(&widget, Qt::Key_Home);
        QTest::keyClick(&widget, Qt::Key_Return);
        QCOMPARE(clicks.count(), 1);

        model.Reset();
        StreamJsonInto(model, HistogramFixture(20, /*stepSeconds=*/1, QStringLiteral("2026-02-01")));
        QTRY_COMPARE(hm.Index().TotalRowCount(), std::uint64_t{20});
        QTest::keyClick(&widget, Qt::Key_Return);
        QCOMPARE(clicks.count(), 1);
        QTest::keyClick(&widget, Qt::Key_Right);
        QTest::keyClick(&widget, Qt::Key_Return);
        QCOMPARE(clicks.count(), 2);
        QCOMPARE(clicks.back().at(0).value<std::size_t>(), std::size_t{0});
    }

    static void TestTheKeyboardChoosesABarAndActsOnIt()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);
        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        widget.resize(400, 100);
        widget.show();
        widget.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&widget));
        widget.setFocus();
        QCOMPARE(widget.accessibleName(), QStringLiteral("Histogram"));

        const QString summary = widget.DetailsText();
        const QSignalSpy clicks(&widget, &HistogramWidget::bucketClicked);
        QTest::keyClick(&widget, Qt::Key_Return);
        QCOMPARE(clicks.count(), 0);

        const QImage without = widget.grab().toImage();
        QTest::keyClick(&widget, Qt::Key_Home);
        // The chosen bar has a frame.
        const QRect plot = widget.PlotRect();
        QVERIFY(widget.grab(plot).toImage() != without.copy(plot));
        const QString first = widget.DetailsText();
        QVERIFY(first != summary);
        QCOMPARE(widget.accessibleDescription(), first);
        QTest::keyClick(&widget, Qt::Key_Right);
        QVERIFY(widget.DetailsText() != first);
        QTest::keyClick(&widget, Qt::Key_Return);
        QCOMPARE(clicks.count(), 1);
        QCOMPARE(clicks.front().at(0).value<std::size_t>(), std::size_t{1});
        QTest::keyClick(&widget, Qt::Key_Left);
        QCOMPARE(widget.DetailsText(), first);
        QTest::keyClick(&widget, Qt::Key_End);
        QTest::keyClick(&widget, Qt::Key_Return);
        QCOMPARE(clicks.back().at(0).value<std::size_t>(), hm.Index().Buckets().size() - 1);

        const QSignalSpy ranges(&widget, &HistogramWidget::timeRangeSelected);
        QContextMenuEvent request(QContextMenuEvent::Keyboard, QPoint(), widget.mapToGlobal(QPoint()));
        QApplication::sendEvent(&widget, &request);
        auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu != nullptr);
        QVERIFY(menu->actions().front()->isEnabled());
        menu->actions().front()->trigger();
        QCOMPARE(ranges.count(), 1);
        QCOMPARE(
            ranges.front().at(0).toLongLong(),
            hm.Index().BucketStart(hm.Index().Buckets().size() - 1).time_since_epoch().count()
        );
        menu->close();
    }

    static void TestTheMenuActsOnTheBarUnderThePointer()
    {
        LogModel model(Services().theme);
        HistogramModel hm(&model, /*anchors=*/nullptr);
        HistogramWidget widget(&hm, Services().theme);
        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        widget.resize(400, 100);

        const QSignalSpy ranges(&widget, &HistogramWidget::timeRangeSelected);
        const auto open = [&widget](QContextMenuEvent::Reason reason, const QPoint &position) {
            QContextMenuEvent request(reason, position, widget.mapToGlobal(position));
            QApplication::sendEvent(&widget, &request);
            return qobject_cast<QMenu *>(QApplication::activePopupWidget());
        };
        const QPoint bar(widget.width() / 2, widget.height() / 2);
        const QPoint details(bar.x(), widget.height() - 4);

        // There is no bar in the strip below the bars, and the keyboard has not chosen one.
        for (const auto &[reason, position] :
             {std::pair(QContextMenuEvent::Mouse, details), std::pair(QContextMenuEvent::Keyboard, bar)})
        {
            QMenu *const menu = open(reason, position);
            QVERIFY(menu != nullptr);
            QVERIFY(!menu->actions().front()->isEnabled());
            menu->close();
        }

        QMenu *const menu = open(QContextMenuEvent::Mouse, bar);
        QVERIFY(menu != nullptr);
        menu->actions().front()->trigger();
        QCOMPARE(ranges.count(), 1);
        // One bar is one second, without its last microsecond.
        QCOMPARE(ranges.front().at(1).toLongLong() - ranges.front().at(0).toLongLong(), 999'999);

        const auto *const sizes = menu->findChild<QMenu *>();
        QVERIFY(sizes->actions().at(0)->isChecked());
        sizes->actions().at(2)->trigger();
        QCOMPARE(hm.Index().BucketSize(), loglib::HistogramBucketSize::OneMinute);
        menu->actions().back()->trigger();
        QCOMPARE(hm.Index().BucketSize(), loglib::HistogramBucketSize::OneSecond);
        menu->close();
    }

    /// End-to-end: `AddTimeRangeFilterFromHistogram` installs a
    /// `Type::Time` filter under the sentinel `histogram-time-range`
    /// ID so a second drag replaces it instead of stacking. Guards
    /// the plumbing from `mouseReleaseEvent` to `MainWindow::mFilters`.
    static void TestMainWindowInstallsHistogramTimeRangeFilter()
    {
        TestWindow window;
        const HistogramFixture fixture(30, /*stepSeconds=*/1);
        OpenFixtureInMainWindow(window, fixture);

        auto *dock = window.findChild<HistogramDock *>();
        QVERIFY(dock != nullptr);
        const HistogramModel *hm = dock->Model();
        QVERIFY(hm != nullptr);
        QVERIFY(hm->HasTimeColumn());

        const auto range = hm->ObservedRange();
        QVERIFY(range.has_value());
        const qint64 from = range->min.time_since_epoch().count();
        const qint64 to = range->max.time_since_epoch().count();

        emit dock->timeRangeSelected(from, to);

        const auto &filters = window.ActiveSession()->Filters().ById();
        const auto it = filters.find("histogram-time-range");
        QVERIFY2(it != filters.end(), "sentinel filter ID must be installed");
        QVERIFY(std::holds_alternative<loglib::TimeCondition>(it->second.condition.test));
        QCOMPARE(
            it->second.condition.columnKeys,
            window.ActiveSession()->Model()->Layout().Columns()[static_cast<size_t>(hm->TimeColumnIndex())].keys
        );
        QVERIFY(std::get<loglib::TimeCondition>(it->second.condition.test).begin.has_value());
        QVERIFY(std::get<loglib::TimeCondition>(it->second.condition.test).end.has_value());
        QCOMPARE(*std::get<loglib::TimeCondition>(it->second.condition.test).begin, from);
        QCOMPARE(*std::get<loglib::TimeCondition>(it->second.condition.test).end, to);

        // A second drag must replace the filter, not stack a second.
        emit dock->timeRangeSelected(from, from);
        const auto &filters2 = window.ActiveSession()->Filters().ById();
        QCOMPARE(filters2.count("histogram-time-range"), std::size_t{1});
        QCOMPARE(*std::get<loglib::TimeCondition>(filters2.at("histogram-time-range").condition.test).end, from);
    }

    /// End-to-end: `JumpToFirstRowInBucket` moves the table's
    /// current selection to the source row of the first row in
    /// that bucket. With 1 s rows and the auto rung `OneSecond`,
    /// bucket `0` maps to source row `0`.
    static void TestMainWindowJumpToFirstRowInBucket()
    {
        TestWindow window;
        const HistogramFixture fixture(10, /*stepSeconds=*/1);
        OpenFixtureInMainWindow(window, fixture);

        auto *dock = window.findChild<HistogramDock *>();
        QVERIFY(dock != nullptr);
        HistogramModel *hm = dock->Model();
        QVERIFY(hm != nullptr);
        // Pin the rung so the bucket->row mapping is deterministic.
        hm->SetBucketSize(loglib::HistogramBucketSize::OneSecond);

        emit dock->bucketClicked(0);

        auto *table = window.findChild<QTableView *>();
        QVERIFY(table != nullptr);
        const QModelIndex currentProxy = table->currentIndex();
        QVERIFY2(currentProxy.isValid(), "JumpToFirstRowInBucket must move the current index");
        // Current index lives in the proxy chain; walk each proxy
        // to reach the source row.
        QModelIndex idx = currentProxy;
        while (const auto *proxy = qobject_cast<const QAbstractProxyModel *>(idx.model()))
        {
            idx = proxy->mapToSource(idx);
        }
        QCOMPARE(idx.row(), 0);
    }

    /// Anchoring a row flips the matching bucket's slot bit in
    /// `AnchorSlotsPerBucket()` and turns on `HasAnchorTicks()`.
    /// Streams 10 rows 1 s apart at the finest rung (one row per
    /// bucket), anchors row 5 at slot 3, inspects the bitmask.
    static void TestAnchorTickShowsBucketWithAnchor()
    {
        AnchorManager anchors;
        LogModel model(Services().theme, /*parent=*/nullptr, &anchors);
        HistogramModel hm(&model, /*anchors=*/&anchors);

        constexpr int ROWS = 10;
        const HistogramFixture fixture(ROWS, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        hm.SetBucketSize(loglib::HistogramBucketSize::OneSecond);
        QVERIFY(hm.HasTimeColumn());
        QCOMPARE(hm.Index().Buckets().size(), static_cast<std::size_t>(ROWS));
        QVERIFY(!hm.HasAnchorTicks());

        constexpr int TARGET_ROW = 5;
        constexpr std::uint8_t TARGET_SLOT = 3;
        const auto key = model.Anchors().KeyOf(TARGET_ROW);
        QVERIFY2(key.has_value(), "AnchorKeyForRow(5) must resolve after streaming");
        QSignalSpy anchorSpy(&hm, &HistogramModel::anchorBucketsChanged);
        anchors.SetAnchor(*key, TARGET_SLOT);
        ExpectAnchorBucketsChanged(anchorSpy);

        QVERIFY(hm.HasAnchorTicks());
        const auto anchorMasks = hm.AnchorSlotsPerBucket();
        QVERIFY(anchorMasks.size() == hm.Index().Buckets().size());
        QVERIFY2(
            anchorMasks[TARGET_ROW].test(TARGET_SLOT), "target bucket must carry the anchor slot bit after SetAnchor"
        );
        // Every other bucket must stay empty (no OR into neighbours).
        for (std::size_t i = 0; i < anchorMasks.size(); ++i)
        {
            if (i == static_cast<std::size_t>(TARGET_ROW))
            {
                continue;
            }
            QVERIFY2(anchorMasks[i].none(), "non-target buckets must stay empty");
        }
    }

    /// Removing the only anchor clears the bucket's mask and flips
    /// `HasAnchorTicks()` back to false. Guards a leak where the
    /// incremental update forgot to decrement the popcount cache.
    static void TestAnchorTickRespondsToRemoval()
    {
        AnchorManager anchors;
        LogModel model(Services().theme, /*parent=*/nullptr, &anchors);
        HistogramModel hm(&model, /*anchors=*/&anchors);

        constexpr int ROWS = 10;
        const HistogramFixture fixture(ROWS, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        hm.SetBucketSize(loglib::HistogramBucketSize::OneSecond);

        constexpr int TARGET_ROW = 5;
        constexpr std::uint8_t TARGET_SLOT = 3;
        const auto key = model.Anchors().KeyOf(TARGET_ROW);
        QVERIFY(key.has_value());
        QSignalSpy addSpy(&hm, &HistogramModel::anchorBucketsChanged);
        anchors.SetAnchor(*key, TARGET_SLOT);
        ExpectAnchorBucketsChanged(addSpy);
        QVERIFY(hm.HasAnchorTicks());

        // Fresh spy so the earlier add emission doesn't satisfy the
        // wait prematurely.
        QSignalSpy removeSpy(&hm, &HistogramModel::anchorBucketsChanged);
        anchors.RemoveAnchor(*key);
        ExpectAnchorBucketsChanged(removeSpy);

        QVERIFY2(!hm.HasAnchorTicks(), "HasAnchorTicks must flip back to false after the last anchor is removed");
        const auto anchorMasks = hm.AnchorSlotsPerBucket();
        QVERIFY2(
            anchorMasks.empty() || anchorMasks[TARGET_ROW].none(),
            "target bucket's mask must be cleared after RemoveAnchor"
        );
    }

    /// When the widget is narrower than the bucket count, paint folds
    /// adjacent buckets into one visual column (`stride > 1`). The
    /// anchor tick strip must fold the same way, or a lonely anchor
    /// vanishes when its bucket shares a column with empty neighbours.
    static void TestAnchorTickHandlesStride()
    {
        AnchorManager anchors;
        LogModel model(Services().theme, /*parent=*/nullptr, &anchors);
        HistogramModel hm(&model, /*anchors=*/&anchors);
        ThemeControl theme(TestSettings(), TestFolders().themes, QApplication::font());
        HistogramWidget widget(&hm, theme);

        // 120 buckets against a ~40 px plot width forces stride >= 3.
        constexpr int ROWS = 120;
        const HistogramFixture fixture(ROWS, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        hm.SetBucketSize(loglib::HistogramBucketSize::OneSecond);
        QCOMPARE(hm.Index().Buckets().size(), static_cast<std::size_t>(ROWS));

        // Anchor mid-way, in a bucket that is not the first of its
        // visual column, so the fold has to absorb it.
        constexpr int TARGET_ROW = 61;
        constexpr std::uint8_t TARGET_SLOT = 2;
        const auto key = model.Anchors().KeyOf(TARGET_ROW);
        QVERIFY(key.has_value());
        QSignalSpy anchorSpy(&hm, &HistogramModel::anchorBucketsChanged);
        anchors.SetAnchor(*key, TARGET_SLOT);
        ExpectAnchorBucketsChanged(anchorSpy);
        QVERIFY(hm.HasAnchorTicks());

        // Small widget -> narrow plot -> stride > 1.
        widget.resize(60, 100);
        QCoreApplication::processEvents();
        const QRect strip = widget.AnchorTickRect();
        QVERIFY(!strip.isEmpty());

        const QImage withAnchor = widget.grab(strip).toImage();

        // Clicks along the strip find the anchor in one column.
        const QSignalSpy clickSpy(&widget, &HistogramWidget::anchorClicked);
        for (int x = strip.left(); x <= strip.right(); ++x)
        {
            QTest::mouseClick(&widget, Qt::LeftButton, Qt::NoModifier, QPoint(x, strip.center().y()));
        }
        QVERIFY2(!clickSpy.isEmpty(), "a column that merges several buckets must keep their anchor");
        QVERIFY(clickSpy.size() < strip.width());
        for (const QList<QVariant> &click : clickSpy)
        {
            QCOMPARE(click.value(0).toInt(), TARGET_ROW);
        }

        QSignalSpy removeSpy(&hm, &HistogramModel::anchorBucketsChanged);
        anchors.RemoveAnchor(*key);
        ExpectAnchorBucketsChanged(removeSpy);
        QVERIFY2(widget.grab(strip).toImage() != withAnchor, "the merged column must paint the tick of the anchor");
    }

    /// Clicking on the anchor tick strip routes to `anchorClicked`
    /// with the anchored source row, not `bucketClicked` with a
    /// bucket index. Without this the click lands on the bucket's
    /// first row instead of the anchor the user pointed at.
    static void TestClickOnTickJumpsToAnchoredRow()
    {
        AnchorManager anchors;
        LogModel model(Services().theme, /*parent=*/nullptr, &anchors);
        HistogramModel hm(&model, /*anchors=*/&anchors);
        HistogramWidget widget(&hm, Services().theme);

        constexpr int ROWS = 30;
        const HistogramFixture fixture(ROWS, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        hm.SetBucketSize(loglib::HistogramBucketSize::OneSecond);

        constexpr int TARGET_ROW = 5;
        constexpr std::uint8_t TARGET_SLOT = 3;
        const auto key = model.Anchors().KeyOf(TARGET_ROW);
        QVERIFY(key.has_value());
        QSignalSpy anchorBucketsSpy(&hm, &HistogramModel::anchorBucketsChanged);
        anchors.SetAnchor(*key, TARGET_SLOT);
        ExpectAnchorBucketsChanged(anchorBucketsSpy);
        QVERIFY(hm.HasAnchorTicks());

        // Wide widget -> stride 1, so column N maps to raw bucket N.
        widget.resize(600, 100);
        QCoreApplication::processEvents();

        const QRect tickRect = widget.AnchorTickRect();
        QVERIFY2(tickRect.height() > 0, "AnchorTickRect must be non-empty when an anchor exists");

        // Click on the tick strip inside the anchored column.
        // At stride 1, column N is raw bucket N.
        const QRect plotRect = widget.PlotRect();
        const double columnWidth = static_cast<double>(plotRect.width()) / static_cast<double>(ROWS);
        const int columnX = plotRect.left() + static_cast<int>((TARGET_ROW + 0.5) * columnWidth);
        const int tickY = tickRect.top() + (tickRect.height() / 2);
        const QPoint tickPoint(columnX, tickY);

        const QSignalSpy anchorSpy(&widget, &HistogramWidget::anchorClicked);
        const QSignalSpy bucketSpy(&widget, &HistogramWidget::bucketClicked);
        QVERIFY(anchorSpy.isValid());
        QVERIFY(bucketSpy.isValid());

        QMouseEvent press(
            QEvent::MouseButtonPress, tickPoint, widget.mapToGlobal(tickPoint), Qt::LeftButton, Qt::LeftButton, {}
        );
        QMouseEvent release(
            QEvent::MouseButtonRelease, tickPoint, widget.mapToGlobal(tickPoint), Qt::LeftButton, Qt::NoButton, {}
        );
        QApplication::sendEvent(&widget, &press);
        QApplication::sendEvent(&widget, &release);

        QCOMPARE(anchorSpy.count(), 1);
        QCOMPARE(bucketSpy.count(), 0);
        QCOMPARE(anchorSpy.first().value(0).toInt(), TARGET_ROW);
    }

    /// A click below the tick strip still routes through
    /// `bucketClicked`, even when the same column carries an anchor
    /// tick above. Guards against the tick-click path swallowing
    /// bar clicks in anchored columns.
    static void TestClickBelowTickStripEmitsBucketClicked()
    {
        AnchorManager anchors;
        LogModel model(Services().theme, /*parent=*/nullptr, &anchors);
        HistogramModel hm(&model, /*anchors=*/&anchors);
        HistogramWidget widget(&hm, Services().theme);

        constexpr int ROWS = 30;
        const HistogramFixture fixture(ROWS, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);
        hm.SetBucketSize(loglib::HistogramBucketSize::OneSecond);

        const auto key = model.Anchors().KeyOf(5);
        QVERIFY(key.has_value());
        QSignalSpy anchorBucketsSpy(&hm, &HistogramModel::anchorBucketsChanged);
        anchors.SetAnchor(*key, 0);
        ExpectAnchorBucketsChanged(anchorBucketsSpy);

        widget.resize(600, 100);
        QCoreApplication::processEvents();

        // Mid-plot click sits well below the ~10 px tick strip, so
        // the bar-click path should win.
        const QRect plotRect = widget.PlotRect();
        const QPoint bar(plotRect.center());

        const QSignalSpy anchorSpy(&widget, &HistogramWidget::anchorClicked);
        const QSignalSpy bucketSpy(&widget, &HistogramWidget::bucketClicked);
        QVERIFY(anchorSpy.isValid());
        QVERIFY(bucketSpy.isValid());

        QMouseEvent press(QEvent::MouseButtonPress, bar, widget.mapToGlobal(bar), Qt::LeftButton, Qt::LeftButton, {});
        QMouseEvent release(QEvent::MouseButtonRelease, bar, widget.mapToGlobal(bar), Qt::LeftButton, Qt::NoButton, {});
        QApplication::sendEvent(&widget, &press);
        QApplication::sendEvent(&widget, &release);

        QCOMPARE(bucketSpy.count(), 1);
        QCOMPARE(anchorSpy.count(), 0);
    }

    /// Adding an anchor must not resize `PlotRect`: the tick strip is
    /// an overlay over the top of the bars, not reserved chrome. This
    /// keeps the bars from visibly reflowing on anchor toggles.
    static void TestPlotRectStableAcrossAnchorToggle()
    {
        AnchorManager anchors;
        LogModel model(Services().theme, /*parent=*/nullptr, &anchors);
        HistogramModel hm(&model, /*anchors=*/&anchors);
        HistogramWidget widget(&hm, Services().theme);

        const HistogramFixture fixture(10, /*stepSeconds=*/1);
        StreamJsonInto(model, fixture);
        WaitForBucketsChanged(hm);

        widget.resize(400, 120);
        const QRect plotBefore = widget.PlotRect();
        QVERIFY(plotBefore.height() > 0);

        const auto key = model.Anchors().KeyOf(3);
        QVERIFY(key.has_value());
        QSignalSpy anchorSpy(&hm, &HistogramModel::anchorBucketsChanged);
        anchors.SetAnchor(*key, 1);
        ExpectAnchorBucketsChanged(anchorSpy);
        QVERIFY(hm.HasAnchorTicks());

        const QRect plotAfter = widget.PlotRect();
        QCOMPARE(plotAfter, plotBefore);
    }

    /// Without an anchor, the tick strip reserves no pixels. Compares
    /// the height of `AnchorTickRect()` for three cases: no
    /// anchor manager, empty manager, streamed rows but no anchors.
    static void TestAnchorTickHiddenWithoutAnchors()
    {
        // Baseline: no anchor manager wired at all.
        LogModel modelBaseline(Services().theme);
        HistogramModel hmBaseline(&modelBaseline, /*anchors=*/nullptr);
        HistogramWidget widgetBaseline(&hmBaseline, Services().theme);
        widgetBaseline.resize(400, 120);
        const int baselineHeight = widgetBaseline.AnchorTickRect().height();
        QCOMPARE(baselineHeight, 0);

        // Empty anchor manager wired: same layout as the baseline.
        AnchorManager emptyAnchors;
        LogModel modelWithEmptyAnchors(Services().theme, /*parent=*/nullptr, &emptyAnchors);
        HistogramModel hmEmpty(&modelWithEmptyAnchors, /*anchors=*/&emptyAnchors);
        HistogramWidget widgetEmpty(&hmEmpty, Services().theme);
        widgetEmpty.resize(400, 120);
        QCOMPARE(widgetEmpty.AnchorTickRect().height(), 0);

        // Rows streamed in but no anchors -> strip stays collapsed.
        AnchorManager streamedAnchors;
        LogModel modelStreamed(Services().theme, /*parent=*/nullptr, &streamedAnchors);
        HistogramModel hmStreamed(&modelStreamed, /*anchors=*/&streamedAnchors);
        HistogramWidget widgetStreamed(&hmStreamed, Services().theme);
        widgetStreamed.resize(400, 120);
        const HistogramFixture fixture(10, /*stepSeconds=*/1);
        StreamJsonInto(modelStreamed, fixture);
        WaitForBucketsChanged(hmStreamed);
        QCOMPARE(widgetStreamed.AnchorTickRect().height(), 0);
    }
};

QTEST_MAIN(HistogramDockTest)

#include "test_histogram_dock.moc"
