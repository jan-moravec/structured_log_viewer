/** Tests for the search for the name that somebody most likely meant. */

#include "support/similar_name.hpp"

#include <QTest>

using namespace logapp;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SimilarNameTest : public QObject
{
    Q_OBJECT

private slots:
    static void TestFindsTheClosestName_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("expected");
        QTest::newRow("missing letter") << QStringLiteral("evel") << QStringLiteral("level");
        QTest::newRow("extra letter") << QStringLiteral("levell") << QStringLiteral("level");
        QTest::newRow("swapped letters") << QStringLiteral("sevrice") << QStringLiteral("service");
        QTest::newRow("other case") << QStringLiteral("SERVICE") << QStringLiteral("service");
        QTest::newRow("closest of two") << QStringLiteral("services") << QStringLiteral("services2");
        QTest::newRow("three changes") << QStringLiteral("srvc1") << QString();
        QTest::newRow("too short") << QStringLiteral("x") << QString();
        QTest::newRow("empty") << QString() << QString();
    }

    static void TestFindsTheClosestName()
    {
        QFETCH(const QString, name);
        QFETCH(const QString, expected);
        const QStringList names{
            QStringLiteral("id"),
            QStringLiteral("services2"),
            QStringLiteral("service"),
            QStringLiteral("level"),
        };
        QCOMPARE(logapp::FindSimilarName(name, names), expected);
    }
};

QTEST_APPLESS_MAIN(SimilarNameTest)

#include "similar_name_test.moc"
