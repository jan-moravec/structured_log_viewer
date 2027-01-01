/** Tests for the messages that wait for tabs which are not selected. */

#include "tabs/tab_notices.hpp"

#include <QSignalSpy>
#include <QString>
#include <QTest>

using namespace logapp;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class TabNoticesTest : public QObject
{
    Q_OBJECT

private slots:
    static void TestAMessageWaitsUntilItIsTaken()
    {
        TabNotices notices;
        const SessionInstanceId tab = SessionInstanceId::Next();
        const SessionInstanceId other = SessionInstanceId::Next();
        QVERIFY(notices.Of(tab).IsEmpty());

        notices.AddStatus(tab, QStringLiteral("Exported"), 5000);
        notices.AddFailure(tab, QStringLiteral("Export Failed"), QStringLiteral("disk full"));
        notices.OfferParseErrors(tab);
        QVERIFY(notices.Of(tab).HasFailure());
        QVERIFY(notices.Of(other).IsEmpty());

        const TabNotice taken = notices.Take(tab);
        QCOMPARE(taken.statusMessage, QStringLiteral("Exported"));
        QCOMPARE(taken.statusTimeoutMs, 5000);
        QCOMPARE(taken.failureTitle, QStringLiteral("Export Failed"));
        QCOMPARE(taken.failureMessage, QStringLiteral("disk full"));
        QVERIFY(taken.offerParseErrors);
        QVERIFY(notices.Take(tab).IsEmpty());
    }

    static void TestANewerMessageReplacesTheOlderOne()
    {
        TabNotices notices;
        const SessionInstanceId tab = SessionInstanceId::Next();
        notices.AddStatus(tab, QStringLiteral("first"), 1000);
        notices.AddStatus(tab, QStringLiteral("second"), 2000);
        notices.AddFailure(tab, QStringLiteral("first"), QStringLiteral("first"));
        notices.AddFailure(tab, QStringLiteral("second"), QStringLiteral("second"));

        const TabNotice taken = notices.Take(tab);
        QCOMPARE(taken.statusMessage, QStringLiteral("second"));
        QCOMPARE(taken.statusTimeoutMs, 2000);
        QCOMPARE(taken.failureTitle, QStringLiteral("second"));
    }

    static void TestEveryChangeIsReportedWithItsTab()
    {
        TabNotices notices;
        const SessionInstanceId tab = SessionInstanceId::Next();
        QSignalSpy changes(&notices, &TabNotices::changed);

        notices.OfferParseErrors(tab);
        (void)notices.Take(tab);
        QCOMPARE(changes.count(), 2);
        QCOMPARE(changes.last().first().value<SessionInstanceId>(), tab);

        // Taking from a tab without a message changes nothing.
        (void)notices.Take(tab);
        QCOMPARE(changes.count(), 2);
    }
};

QTEST_MAIN(TabNoticesTest)
#include "tab_notices_test.moc"
