/** Tests for the filters of one session. They need no window. */

#include "filter_conditions.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"
#include "test_tab.hpp"
#include "test_window.hpp"

#include <loglib/config/filter_expression.hpp>

#include <QSignalSpy>
#include <QTest>

#include <memory>
#include <string>
#include <utility>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr const char *LINES = "{\"kind\":\"b\",\"n\":1}\n{\"kind\":\"a\",\"n\":2}\n{\"kind\":\"b\",\"n\":3}\n";

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class SessionFiltersTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] SessionFilters &Filters() const
    {
        return mTab->session.Filters();
    }

    [[nodiscard]] int ShownRows() const
    {
        return mTab->session.FilterProxy()->rowCount();
    }

    /** A filter that lets the rows with the given values through. */
    [[nodiscard]] SessionFilter Kinds(const QStringList &values) const
    {
        return {.condition = FilterOn(*mTab->Model(), 0, Values(values))};
    }

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        mTab = std::make_unique<TestTab>();
        QVERIFY(mTab->Open(LINES));
    }

    void cleanup()
    {
        mTab.reset();
        ResetServices();
    }

    void TestAFilterHidesRowsUntilItIsSwitchedOffOrRemoved()
    {
        QSignalSpy changed(&Filters(), &SessionFilters::changed);
        Filters().Set("only a", Kinds({QStringLiteral("a")}));
        QCOMPARE(ShownRows(), 1);
        QVERIFY(Filters().HasAny());
        QVERIFY(!Filters().HasAdvancedConditions());
        QCOMPARE(changed.count(), 1);
        QVERIFY(changed.back().front().toBool());

        Filters().SetEnabled("only a", false);
        QCOMPARE(ShownRows(), 3);
        QVERIFY(!Filters().IsEnabled("only a"));
        QVERIFY(Filters().HasAny());

        Filters().SetEnabled("only a", true);
        QCOMPARE(ShownRows(), 1);

        Filters().Remove("only a");
        QCOMPARE(ShownRows(), 3);
        QVERIFY(!Filters().HasAny());
        QCOMPARE(changed.count(), 4);
    }

    void TestAReplacedFilterMovesToTheEndOfTheMenu()
    {
        Filters().Set("a", Kinds({QStringLiteral("a")}));
        Filters().Set("b", Kinds({QStringLiteral("b"), QStringLiteral("a")}));
        Filters().Set("a", Kinds({QStringLiteral("b")}));
        QCOMPARE(Filters().Order(), (std::vector<std::string>{"b", "a"}));
        QCOMPARE(Filters().ById().size(), std::size_t{2});
        QCOMPARE(ShownRows(), 2);
    }

    void TestAnExpressionThatTheMenuCannotListIsKept()
    {
        const loglib::FilterCondition onlyA = FilterOn(*mTab->Model(), 0, Values({QStringLiteral("a")}));
        const loglib::FilterCondition onlyB = FilterOn(*mTab->Model(), 0, Values({QStringLiteral("b")}));
        loglib::FilterExpression first;
        first.node = loglib::FilterExpression::Leaf{onlyA};
        loglib::FilterExpression second;
        second.node = loglib::FilterExpression::Leaf{onlyB};
        Filters().SetExpression(loglib::MakeOr({first, second}));
        QVERIFY(Filters().HasAdvancedConditions());
        QVERIFY(Filters().ById().empty());
        QCOMPARE(ShownRows(), 3);

        Filters().Set("only a", Kinds({QStringLiteral("a")}));
        QCOMPARE(ShownRows(), 1);
        Filters().RemoveAdvancedConditions();
        QVERIFY(!Filters().HasAdvancedConditions());
        QCOMPARE(Filters().ById().size(), std::size_t{1});
        QCOMPARE(ShownRows(), 1);
    }

    void TestClearingIsAChangeOfTheUserAndResettingIsNot()
    {
        QSignalSpy changed(&Filters(), &SessionFilters::changed);
        Filters().Set("only a", Kinds({QStringLiteral("a")}));
        Filters().Clear();
        QCOMPARE(ShownRows(), 3);
        QVERIFY(changed.back().front().toBool());

        Filters().Set("only a", Kinds({QStringLiteral("a")}));
        Filters().Reset();
        QCOMPARE(ShownRows(), 3);
        QVERIFY(!changed.back().front().toBool());
    }

    void TestTheFiltersStayForTheRowsOfAnotherFile()
    {
        Filters().Set("only a", Kinds({QStringLiteral("a")}));
        QVERIFY(mTab->Append(QStringLiteral("b.jsonl"), "{\"kind\":\"a\",\"n\":4}\n{\"kind\":\"b\",\"n\":5}\n"));
        mTab->session.Loader()->OpenFiles({mTab->PathOf(QStringLiteral("b.jsonl"))});
        QTRY_COMPARE(mTab->Model()->rowCount(), 5);
        QTRY_COMPARE(ShownRows(), 2);
    }

private:
    std::unique_ptr<TestTab> mTab;
};

QTEST_MAIN(SessionFiltersTest)
#include "session_filters_test.moc"
