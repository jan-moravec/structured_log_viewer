/**
 * Load benchmark for the whole main window: how long until a file is loaded and the window is quiet again, and the
 * longest time in which the window could not react.
 *
 * apptest_bench measures the models alone. A window also has the overview rail, the histogram, the column health and
 * the docks, which work on the rows as they arrive or when the load ends, so only a whole window shows a slow scan
 * there. The file is a service log of 500,000 lines. Set WINDOW_LOAD_BENCH_ROWS for another size; the 1 GB tier uses
 * 2,500,000. There is no speed limit in this test. scripts/bench_compare.py compares the figures of two builds.
 */

#include "apptest_support.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "support/qstring_path.hpp"
#include "support/time_zones.hpp"
#include "window/main_window.hpp"
#include "window/session_opener.hpp"

#include <test_common/service_log.hpp>

#include <QEventLoop>
#include <QObject>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

using namespace apptest_support;

namespace
{

using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::duration<double, std::milli>;

constexpr int DEFAULT_ROWS = 500'000;
constexpr int RUNS = 5;
/** The limit for one load. QtTest aborts the whole test after 300 s, so a stall must end earlier to be explained. */
constexpr std::chrono::seconds LOAD_LIMIT{180};

/**
 * Runs on every turn of the event loop and notes how long the turns take. A turn that takes long is a time in which the
 * window did not react.
 */
class LoopWatch
{
public:
    LoopWatch()
        : mStart(Clock::now()), mLast(mStart), mLastBusy(mStart)
    {
        QObject::connect(&mTimer, &QTimer::timeout, &mTimer, [this] {
            const auto now = Clock::now();
            const auto gap = now - mLast;
            mLongest = std::max(mLongest, gap);
            if (gap > BUSY_TURN)
            {
                mLastBusy = now;
            }
            mLast = now;
        });
        mTimer.start(0);
    }

    /**
     * Runs the event loop until the load has finished and the window is quiet. Returns false when the limit passes
     * first.
     *
     * The waits of QtTest do not work here. They sleep for 10 ms whenever the event dispatcher reports that nothing
     * happened, and the Unix dispatcher that Qt uses on macOS does not count a timer with interval 0. Every turn would
     * then look busy and the window would never be quiet. An event loop does not sleep while such a timer runs.
     */
    [[nodiscard]] bool RunUntilQuiet(const Clock::time_point &finished, std::chrono::milliseconds limit) const
    {
        QEventLoop loop;
        // Connected after the slot of the constructor, so it sees the turn that has just ended.
        QObject::connect(&mTimer, &QTimer::timeout, &loop, [this, &loop, &finished] {
            if (finished != Clock::time_point{} && Quiet())
            {
                loop.exit(0);
            }
        });
        QTimer::singleShot(limit, &loop, [&loop] { loop.exit(1); });
        return loop.exec() == 0;
    }

    /** True once no turn has been long for a while, so nothing is left to do. */
    [[nodiscard]] bool Quiet() const
    {
        return mLast - mLastBusy > QUIET_TIME;
    }

    /** The time from the start to the end of the last long turn, or to the given time when that is later. */
    [[nodiscard]] Milliseconds BusyUntil(Clock::time_point earliestEnd) const
    {
        return std::max(mLastBusy, earliestEnd) - mStart;
    }

    [[nodiscard]] Milliseconds LongestTurn() const
    {
        return mLongest;
    }

private:
    static constexpr std::chrono::milliseconds BUSY_TURN{5};
    static constexpr std::chrono::milliseconds QUIET_TIME{300};

    QTimer mTimer;
    Clock::time_point mStart;
    Clock::time_point mLast;
    Clock::time_point mLastBusy;
    Clock::duration mLongest{};
};

[[nodiscard]] double Median(std::vector<double> values)
{
    std::ranges::sort(values);
    return values[values.size() / 2];
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): a QtTest fixture with Q_OBJECT.
class WindowLoadBench : public QObject
{
    Q_OBJECT

private slots:
    static void initTestCase()
    {
        apptest_support::UseTestProfile();
        QVERIFY2(logapp::InitializeTimeZones(), "tzdata must be available next to the test binary");
    }

    static void BenchWindowLoad()
    {
        bool given = false;
        const int fromEnvironment = qEnvironmentVariableIntValue("WINDOW_LOAD_BENCH_ROWS", &given);
        const int rows = given && fromEnvironment > 0 ? fromEnvironment : DEFAULT_ROWS;

        const QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("service.jsonl"));
        const std::uint64_t bytes =
            test_common::WriteServiceLog(logapp::QStringToFsPath(path), static_cast<std::size_t>(rows));

        std::vector<double> totals;
        std::vector<double> longestTurns;
        // The first run warms up the file cache and is not counted.
        for (int run = 0; run <= RUNS; ++run)
        {
            TestWindow window;
            window.resize(1600, 900);
            window.show();
            QTRY_VERIFY(window.isVisible());
            LogModel *model = window.activeSession() != nullptr ? window.activeSession()->Model() : nullptr;
            QVERIFY(model != nullptr);

            Clock::time_point finished;
            QObject::connect(model, &LogModel::streamingFinished, &window, [&finished] { finished = Clock::now(); });
            const LoopWatch watch;
            window.Opener()->Open({path}, SessionOpener::Mode::Replace);
            const bool quiet = watch.RunUntilQuiet(finished, LOAD_LIMIT);
            QVERIFY2(finished != Clock::time_point{}, "the load did not finish in time");
            QVERIFY2(quiet, "the load finished, but the window did not become quiet in time");
            QCOMPARE(model->rowCount(), rows);
            if (run > 0)
            {
                totals.push_back(watch.BusyUntil(finished).count());
                longestTurns.push_back(watch.LongestTurn().count());
            }
        }

        qDebug().noquote() << QStringLiteral("Window load of %1 rows, %2 MB").arg(rows).arg(bytes / 1'000'000);
        qDebug().noquote()
            << QStringLiteral("Window load of %1 rows until quiet: %2 ms").arg(rows).arg(Median(totals), 0, 'f', 1);
        qDebug().noquote() << QStringLiteral("Window load of %1 rows, longest time without reaction: %2 ms")
                                  .arg(rows)
                                  .arg(Median(longestTurns), 0, 'f', 1);
    }
};

QTEST_MAIN(WindowLoadBench)
#include "benchmark_window_load.moc"
