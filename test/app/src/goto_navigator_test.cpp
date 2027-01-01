// Tests for `GotoNavigator`.

#include "session/log_session.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"
#include "views/goto_navigator.hpp"
#include "views/log_session_view.hpp"

#include <QObject>
#include <QSignalSpy>
#include <QTest>

#include <chrono>
#include <cstdint>
#include <memory>

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class GotoNavigatorTest : public QObject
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

    static void TestSelectSourceRowOnEmptyModelSaysThatTheRowIsNotVisible()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(&view->Navigator(), &GotoNavigator::statusMessageRequested);
        view->Navigator().SelectSourceRow(0);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("Row is not currently visible."));
    }

    static void TestSelectSourceRowNegativeIndexSaysThatTheRowIsNotVisible()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(&view->Navigator(), &GotoNavigator::statusMessageRequested);
        view->Navigator().SelectSourceRow(-1);
        QCOMPARE(spy.count(), 1);
    }

    static void TestExecuteGotoLineOnEmptyModelEmitsStatusMessage()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(&view->Navigator(), &GotoNavigator::statusMessageRequested);
        view->Navigator().ExecuteGotoLine(QStringLiteral("1"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("No log loaded."));
    }

    static void TestExecuteGotoTimestampOnEmptyModelEmitsStatusMessage()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(&view->Navigator(), &GotoNavigator::statusMessageRequested);
        view->Navigator().ExecuteGotoTimestamp(QStringLiteral("2024-04-28 12:34:56"), std::chrono::system_clock::now());
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("No log loaded."));
    }

    static void TestParseGotoTimestampRelativeShortcut()
    {
        // Pin the relative-shortcut branch: `-1h` resolves to
        // `now - 1 hour` regardless of TZ, always UTC (isNaive=false).
        const auto now = std::chrono::system_clock::from_time_t(1'700'000'000);
        const auto parsed = GotoNavigator::ParseGotoTimestampInput(QStringLiteral("-1h"), {}, now);
        QVERIFY(parsed.has_value());
        QCOMPARE(parsed->isNaive, false);
        constexpr int64_t MICROS_PER_HOUR = 3'600LL * 1'000'000LL;
        const int64_t expected =
            std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count() - MICROS_PER_HOUR;
        QCOMPARE(parsed->micros, expected);
    }

    static void TestParseGotoTimestampInvalidReturnsNullopt()
    {
        const auto parsed = GotoNavigator::ParseGotoTimestampInput(
            QStringLiteral("not a timestamp"), {}, std::chrono::system_clock::now()
        );
        QVERIFY(!parsed.has_value());
    }

    static void TestClearGotoStickyInputsOnEmptySessionIsSafe()
    {
        // An empty session returns before latching the timestamp;
        // clearing an unset sticky value remains safe.
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        view->Navigator().ExecuteGotoTimestamp(QStringLiteral("bad-input"), std::chrono::system_clock::now());
        QCOMPARE(view->Navigator().LastGotoTimestampInput(), QString());
        view->Navigator().ClearGotoStickyInputs();
        QCOMPARE(view->Navigator().LastGotoTimestampInput(), QString());
    }

    static void TestClearGotoStickyInputsResetsLatchedValue()
    {
        TestTab tab;
        QVERIFY(
            tab.Open("{\"timestamp\":\"2024-04-28T10:00:01+00:00\"}\n{\"timestamp\":\"2024-04-28T10:00:02+00:00\"}\n")
        );
        const QString input = QStringLiteral("2024-04-28T10:00:02+00:00");
        tab.view.Navigator().ExecuteGotoTimestamp(input, std::chrono::system_clock::now());
        QCOMPARE(tab.view.Navigator().LastGotoTimestampInput(), input);
        tab.view.Navigator().ClearGotoStickyInputs();
        QCOMPARE(tab.view.Navigator().LastGotoTimestampInput(), QString());
    }

    static void TestJumpToAnchorOnEmptyAnchorsEmitsStatusMessage()
    {
        auto session = std::make_unique<LogSession>(Services().Session());
        auto view = std::make_unique<LogSessionView>(session.get());
        QSignalSpy spy(&view->Navigator(), &GotoNavigator::statusMessageRequested);
        view->Navigator().JumpToAnchor(/*forward=*/true);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("No anchors set."));
    }
};

QTEST_MAIN(GotoNavigatorTest)
#include "goto_navigator_test.moc"
