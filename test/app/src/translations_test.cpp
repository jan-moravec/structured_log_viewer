/** Tests that the texts with a context that is written out are found by their translations. */

#include "apptest_support.hpp"
#include "models/anchor_manager.hpp"
#include "models/row_anchors.hpp"
#include "session/session_description.hpp"
#include "test_tab.hpp"
#include "window/window_title.hpp"

#include <QCoreApplication>
#include <QScopeGuard>
#include <QTest>
#include <QTranslator>

using namespace logapp;

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class TranslationsTest : public QObject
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

    static void TestTabStateWindowTitleAndAnchorTooltipAreTranslated()
    {
        QTranslator translator;
        QVERIFY(translator.load(QStringLiteral(":/test_translations/test_contexts.qm")));
        QVERIFY(QCoreApplication::installTranslator(&translator));
        const auto remove = qScopeGuard([&translator] { QCoreApplication::removeTranslator(&translator); });

        TestTab tab;
        QVERIFY(tab.Open("{\"msg\": \"start\"}\n"));
        const auto key = tab.Model()->Anchors().KeyOf(0);
        QVERIFY(key.has_value());
        QVERIFY(tab.session.Anchors()->SetAnchor(*key, 0));
        QVERIFY(tab.session.Anchors()->SetAnchorNote(*key, "note"));

        QCOMPARE(DescribeSession(tab.session).state, QStringLiteral("Translated state"));
        const QString title = WindowTitle(tab.session);
        QVERIFY2(title.contains(QStringLiteral("Translated application")), qPrintable(title));
        QCOMPARE(
            tab.Model()->index(0, 0).data(Qt::ToolTipRole).toString(),
            QStringLiteral("<qt>Translated anchor: note</qt>")
        );
    }
};

QTEST_MAIN(TranslationsTest)
#include "translations_test.moc"
