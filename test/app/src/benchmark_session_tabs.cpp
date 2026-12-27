// Tab-switch activation benchmark for the production MainWindow path.
// Fixture: two 100,000-row JSONL tabs, 1,000 anchors each, visible shared
// docks, 10 warm-up switches and 50 measured activations.
//
// Gate (see CONTRIBUTING.md Acceptance bar): p95 ≤ 100 ms. Stay within
// 20 % of the controlled-CI baseline once that number is recorded in
// the PR. Prints hardware class, row counts, dock visibility, and
// p50/p95 on every run. Do not disable this test if a machine misses
// 100 ms; record the hardware class from the WARN line instead.

#include "apptest_support.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_detail_dock.hpp"
#include "models/anchor_manager.hpp"
#include "models/histogram_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "support/qstring_path.hpp"
#include "support/time_zones.hpp"
#include "views/find_bar.hpp"
#include "window/main_window.hpp"
#include "window/session_opener.hpp"
#include "window/session_tabs.hpp"

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>

#include <QApplication>
#include <QDockWidget>
#include <QObject>
#include <QSignalSpy>
#include <QString>
#include <QSysInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest/QtTest>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <ranges>
#include <span>
#include <vector>

using namespace apptest_support;

namespace
{

constexpr int ROW_COUNT = 100'000;
constexpr int ANCHOR_COUNT = 1'000;
constexpr int WARMUP_SWITCHES = 10;
constexpr int MEASURED_SWITCHES = 50;
constexpr double P95_CEILING_MS = 100.0;
constexpr std::uint32_t FIXTURE_SEED = 0xC0FFEEu;
// 2026-01-01T00:00:00Z. Matches the lib benchmark timestamp pin so the
// generated JSONL has a stable time column for histogram rebuilds.
constexpr std::chrono::seconds BENCHMARK_BASE_EPOCH{1'767'225'600};

[[nodiscard]] test_common::TimestampPolicy DeterministicTimestamps()
{
    return {
        .baseTime = std::chrono::system_clock::time_point{BENCHMARK_BASE_EPOCH},
        .interval = std::chrono::milliseconds{1},
    };
}

void WriteJsonlFixture(const QString &path, int rowCount)
{
    const auto records = test_common::GenerateRandomLogRecords(
        static_cast<std::size_t>(rowCount), FIXTURE_SEED, DeterministicTimestamps()
    );
    const test_common::LogFormat format = test_common::JsonLines();
    std::ofstream stream(logapp::QStringToFsPath(path), std::ios::binary);
    QVERIFY2(stream.is_open(), "fixture must open for writing");
    for (const auto &record : records)
    {
        stream << format.writeLine(record) << '\n';
    }
    stream.flush();
    QVERIFY2(stream.good(), "fixture must write completely");
}

void LoadFileIntoActiveTab(MainWindow &window, const QString &path)
{
    LogModel *model = window.activeSession() != nullptr ? window.activeSession()->Model() : nullptr;
    QVERIFY(model != nullptr);
    const QSignalSpy spy(model, &LogModel::streamingFinished);
    window.Opener()->Open({path}, SessionOpener::Mode::Replace);
    QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 180'000);
    QCOMPARE(model->rowCount(), ROW_COUNT);
}

void SeedAnchors(LogSession *session, int count)
{
    QVERIFY(session != nullptr && session->Model() != nullptr && session->Anchors() != nullptr);
    LogModel *model = session->Model();
    const int rows = model->rowCount();
    QVERIFY(rows >= count);
    std::vector<AnchorManager::Key> keys;
    keys.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i)
    {
        const auto key = model->Anchors().KeyOf(i);
        QVERIFY2(key.has_value(), "each seeded row must resolve an anchor key");
        keys.push_back(*key);
    }
    QVERIFY(session->Anchors()->SetAnchors(std::span<const AnchorManager::Key>(keys), 1));
}

template <typename Dock> Dock *ShowDock(MainWindow &window)
{
    auto *dock = window.findChild<Dock *>();
    if (dock != nullptr)
    {
        dock->show();
        dock->raise();
    }
    return dock;
}

[[nodiscard]] QString HardwareClass()
{
    return QStringLiteral("%1 / %2 / %3 threads")
        .arg(QSysInfo::prettyProductName(), QSysInfo::currentCpuArchitecture())
        .arg(QThread::idealThreadCount());
}

void WarnLine(const QString &line)
{
    qWarning().noquote() << line;
    std::fprintf(stderr, "%s\n", qPrintable(line));
    std::fflush(stderr);
}

[[nodiscard]] double PercentileMs(std::vector<double> samples, double percentile)
{
    std::ranges::sort(samples);
    const double index = percentile * static_cast<double>(samples.size() - 1);
    const auto lo = static_cast<std::size_t>(index);
    const auto hi = std::min(lo + 1, samples.size() - 1);
    const double frac = index - static_cast<double>(lo);
    return (samples[lo] * (1.0 - frac)) + (samples[hi] * frac);
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): a QtTest fixture with Q_OBJECT.
class SessionTabsBench : public QObject
{
    Q_OBJECT

private slots:
    static void initTestCase()
    {
        apptest_support::UseTestProfile();
        QVERIFY2(logapp::InitializeTimeZones(), "tzdata must be available next to the test binary");
    }

    static void BenchTabSwitchActivation()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const QString path = temp.filePath(QStringLiteral("tabs.jsonl"));
        WriteJsonlFixture(path, ROW_COUNT);

        TestWindow window;
        LoadFileIntoActiveTab(window, path);
        window.Tabs()->AddTab();
        LoadFileIntoActiveTab(window, path);

        LogSession *sessionA = window.Tabs()->SessionAt(0);
        LogSession *sessionB = window.Tabs()->SessionAt(1);
        QVERIFY(sessionA != nullptr && sessionB != nullptr);
        SeedAnchors(sessionA, ANCHOR_COUNT);
        SeedAnchors(sessionB, ANCHOR_COUNT);

        window.show();
        window.resize(1600, 900);
        auto *histogram = ShowDock<HistogramDock>(window);
        auto *findBar = window.findChild<FindBar *>();
        auto *anchors = ShowDock<AnchorsDock>(window);
        auto *parseErrors = ShowDock<ParseErrorsDock>(window);
        auto *recordDetail = ShowDock<RecordDetailDock>(window);
        QVERIFY(
            histogram != nullptr && findBar != nullptr && anchors != nullptr && parseErrors != nullptr &&
            recordDetail != nullptr
        );
        findBar->show();
        QTRY_VERIFY(histogram->isVisible());
        QTRY_VERIFY(findBar->isVisible());
        QTRY_VERIFY(anchors->isVisible());
        QTRY_VERIFY(parseErrors->isVisible());
        QTRY_VERIFY(recordDetail->isVisible());
        QVERIFY2(
            histogram->Model()->HasTimeColumn(), "fixture must promote a time column so histogram rebuilds on switch"
        );
        QTRY_VERIFY(!histogram->Model()->IsDeferredBindPending());
        QVERIFY(!histogram->Model()->Index().Empty());

        const QString hardware = HardwareClass();
        WarnLine(QStringLiteral("[session_tabs] hardware: %1").arg(hardware));
        WarnLine(QStringLiteral("[session_tabs] rows: tab0=%1 tab1=%2 anchors=%3")
                     .arg(sessionA->Model()->rowCount())
                     .arg(sessionB->Model()->rowCount())
                     .arg(ANCHOR_COUNT));
        const auto yesNo = [](bool visible) { return visible ? QStringLiteral("yes") : QStringLiteral("no"); };
        WarnLine(QStringLiteral(
                     "[session_tabs] docks visible: histogram=%1 find=%2 anchors=%3 parseErrors=%4 recordDetail=%5"
        )
                     .arg(
                         yesNo(histogram->isVisible()),
                         yesNo(findBar->isVisible()),
                         yesNo(anchors->isVisible()),
                         yesNo(parseErrors->isVisible()),
                         yesNo(recordDetail->isVisible())
                     ));

        int next = 0;
        for (int i = 0; i < WARMUP_SWITCHES; ++i)
        {
            window.Tabs()->setCurrentIndex(next);
            next = 1 - next;
        }

        std::vector<double> samples;
        samples.reserve(static_cast<std::size_t>(MEASURED_SWITCHES));
        for (int i = 0; i < MEASURED_SWITCHES; ++i)
        {
            const auto t0 = std::chrono::steady_clock::now();
            window.Tabs()->setCurrentIndex(next);
            const auto elapsed = std::chrono::steady_clock::now() - t0;
            samples.push_back(std::chrono::duration<double, std::milli>(elapsed).count());
            next = 1 - next;
        }

        const double p50 = PercentileMs(samples, 0.50);
        const double p95 = PercentileMs(samples, 0.95);
        WarnLine(QStringLiteral("[session_tabs] activation p50=%1 ms p95=%2 ms (n=%3)")
                     .arg(p50, 0, 'f', 3)
                     .arg(p95, 0, 'f', 3)
                     .arg(MEASURED_SWITCHES));

        QVERIFY2(
            p95 <= P95_CEILING_MS,
            qPrintable(QStringLiteral("tab-switch p95 %1 ms exceeds %2 ms on %3")
                           .arg(p95, 0, 'f', 3)
                           .arg(P95_CEILING_MS, 0, 'f', 0)
                           .arg(hardware))
        );
    }
};

QTEST_MAIN(SessionTabsBench)
#include "benchmark_session_tabs.moc"
