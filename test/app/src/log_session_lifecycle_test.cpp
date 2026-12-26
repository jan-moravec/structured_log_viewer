// Tests for session lifecycle defaults and close preconditions.

#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"

#include <QObject>
#include <QTest>

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class LogSessionLifecycleTest : public QObject
{
    Q_OBJECT

private slots:
    static void TestDefaultPresentationSnapshotIsIdle()
    {
        const LogSession session;
        const SessionPresentationSnapshot snapshot = session.PresentationSnapshot();
        QCOMPARE(session.SourceMode(), SessionSourceMode::Empty);
        QCOMPARE(snapshot.operations, 0U);
        QCOMPARE(snapshot.rowCount, static_cast<qsizetype>(0));
        QCOMPARE(snapshot.errorCount, static_cast<qsizetype>(0));
        QVERIFY(snapshot.shortLabel.isEmpty());
        QVERIFY(snapshot.tooltip.isEmpty());
        QCOMPARE(snapshot.statusSummary, QStringLiteral("Idle"));
    }

    static void TestFreshSessionClosesSilently()
    {
        const LogSession session;
        QCOMPARE(session.CloseDecision(), SessionCloseDecision::Silent);
    }
};

QTEST_MAIN(LogSessionLifecycleTest)
#include "log_session_lifecycle_test.moc"
