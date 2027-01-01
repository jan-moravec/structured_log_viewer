// Tests for session lifecycle defaults and close preconditions.

#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"
#include "session/session_description.hpp"
#include "test_services.hpp"
#include "test_window.hpp"

#include <QObject>
#include <QTest>

using namespace logapp;

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LogSessionLifecycleTest : public QObject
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

    static void TestANewSessionIsDescribedAsIdle()
    {
        const LogSession session(Services().Session());
        const SessionDescription description = DescribeSession(session);
        QCOMPARE(description.state, QStringLiteral("Idle"));
        QVERIFY(LabelsOf(session).tooltip.isEmpty());
        QVERIFY(!description.hasParseErrors);
        QVERIFY(LabelsOf(session).shortLabel.isEmpty());
    }

    static void TestFreshSessionClosesSilently()
    {
        const LogSession session(Services().Session());
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Silent);
    }
};

QTEST_MAIN(LogSessionLifecycleTest)
#include "log_session_lifecycle_test.moc"
