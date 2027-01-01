/** Tests for how the window with the highlight rules works on the rules of the selected tab. */

#include "apptest_wait.hpp"
#include "commands/highlight_rules_controller.hpp"
#include "dialogs/highlight_rules_editor.hpp"
#include "filter_conditions.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/session_filters.hpp"
#include "session_edits.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"

#include <loglib/config/highlight_rule.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFont>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QPoint>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QTimeEdit>
#include <QWidget>

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr auto LINES = "{\"n\":0,\"s\":\"a\"}\n{\"n\":1,\"s\":\"\"}\n";

loglib::HighlightRule RuleOn(
    const std::string &key, const std::string &name, decltype(loglib::FilterCondition::test) test
)
{
    loglib::HighlightRule rule;
    rule.name = name;
    rule.condition = {.columnKeys = {key}, .test = std::move(test)};
    rule.style.backgroundIndex = 1;
    return rule;
}

loglib::HighlightRule AtLeastOne(const std::string &name)
{
    return RuleOn("n", name, loglib::NumberCondition{.min = 1});
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class HighlightRulesControllerTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] HighlightRulesEditor *Editor() const
    {
        return mWindow->findChild<HighlightRulesEditor *>();
    }

    template <class Widget> [[nodiscard]] Widget *Field(const char *name) const
    {
        return Editor()->findChild<Widget *>(QString::fromLatin1(name));
    }

    void Click(const char *button) const
    {
        auto *const found = Field<QPushButton>(button);
        QVERIFY(found != nullptr && found->isEnabled());
        found->click();
    }

    void Type(const QString &text) const
    {
        QTest::keyClicks(Field<QLineEdit>("filterText"), text);
    }

    [[nodiscard]] static const std::vector<loglib::HighlightRule> &RulesOf(const TestTab &tab)
    {
        return tab.session.View().highlightRules;
    }

    void Bind(TestTab &tab) const
    {
        mDialog->Bind(&tab.session, &tab.view);
    }

    std::optional<TestTab> mTab;
    std::optional<QWidget> mWindow;
    HighlightRulesController *mDialog = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mTab.emplace();
        QVERIFY(mTab->Open(LINES));
        mWindow.emplace();
        mDialog = new HighlightRulesController(Services().theme, &*mWindow);
        Bind(*mTab);
    }

    void cleanup()
    {
        mWindow.reset();
        mTab.reset();
    }

    void TestAChangeReachesTheTabAtOnceAndTheRowsAfterAPause()
    {
        mDialog->Open();
        const QSignalSpy matched(mTab->session.Highlights(), &HighlightRuleSet::rulesChanged);
        const QSignalSpy status(&mTab->session, &LogSession::statusMessage);

        Click("highlightRuleNew");
        QCOMPARE(RulesOf(*mTab).size(), std::size_t{1});
        QVERIFY(mTab->session.HasUnsavedChanges());
        Field<QComboBox>("conditionColumn")->setCurrentIndex(2);
        Type(QStringLiteral("late"));
        QCOMPARE(std::get<loglib::TextCondition>(RulesOf(*mTab)[0].condition.test).pattern, std::string{"late"});
        QCOMPARE(SavedConfigurationOf(mTab->session).view.highlightRules, RulesOf(*mTab));
        QCOMPARE(matched.count(), 0);
        QVERIFY(mTab->session.Highlights()->Rules().empty());

        QTRY_COMPARE(mTab->session.Highlights()->Rules(), RulesOf(*mTab));
        WaitToProveAbsence(std::chrono::milliseconds{500});
        QCOMPARE(matched.count(), 1);
        // The list and the form say what is wrong with a rule, so the status bar stays quiet.
        QCOMPARE(status.count(), 0);
    }

    void TestClosingTheEditorColorsTheRowsAtOnce()
    {
        mDialog->Open();
        Click("highlightRuleNew");
        Type(QStringLiteral("0"));
        QVERIFY(mTab->session.Highlights()->Rules().empty());
        QVERIFY(Editor()->close());
        QCOMPARE(mTab->session.Highlights()->Rules(), RulesOf(*mTab));
        QCOMPARE(mTab->session.Highlights()->LastMatchFor(0), std::optional<std::size_t>{0});
    }

    void TestAChangeColorsTheTabInWhichItWasMade()
    {
        TestTab other;
        QVERIFY(other.Open(LINES));
        mDialog->Open();
        Click("highlightRuleNew");
        Bind(other);
        QVERIFY(Editor()->Rules().empty());

        QTRY_COMPARE(mTab->session.Highlights()->Rules().size(), std::size_t{1});
        QVERIFY(other.session.Highlights()->Rules().empty());
        QVERIFY(RulesOf(other).empty());
    }

    void TestAnEditChangesOnlyTheFieldThatWasEdited_data()
    {
        QTest::addColumn<QStringList>("keys");
        QTest::addColumn<double>("min");
        QTest::newRow("a column that is not in the log") << QStringList{"nowhere"} << 1.0;
        QTest::newRow("a column found by several keys") << QStringList{"n", "n"} << 1.0;
        QTest::newRow("a number with many decimals") << QStringList{"n"} << 1.23456789;
    }

    void TestAnEditChangesOnlyTheFieldThatWasEdited()
    {
        QFETCH(const QStringList, keys);
        QFETCH(const double, min);
        loglib::HighlightRule rule = AtLeastOne("kept");
        rule.condition.columnKeys.clear();
        for (const QString &key : keys)
        {
            rule.condition.columnKeys.push_back(key.toStdString());
        }
        rule.condition.test = loglib::NumberCondition{.min = min};
        mTab->session.SetHighlightRules({rule});
        mDialog->Open();

        Field<QCheckBox>("highlightRuleBold")->click();

        rule.style.bold = true;
        QCOMPARE(RulesOf(*mTab), std::vector{rule});
    }

    void TestAnEditOfABoundLeavesTheOtherBound()
    {
        // An edit of one bound must not write the other one back from its field.
        loglib::HighlightRule rule = RuleOn("n", "kept", loglib::NumberCondition{.min = 1.23456789});
        mTab->session.SetHighlightRules({rule});
        mDialog->Open();

        Field<QLineEdit>("numberMax")->setText(QStringLiteral("5"));
        rule.condition.test = loglib::NumberCondition{.min = 1.23456789, .max = 5};
        QCOMPARE(RulesOf(*mTab), std::vector{rule});

        Field<QLineEdit>("numberMin")->clear();
        rule.condition.test = loglib::NumberCondition{.max = 5};
        QCOMPARE(RulesOf(*mTab), std::vector{rule});
    }

    void TestAnEditOfABooleanRuleChangesOneValue()
    {
        loglib::HighlightRule rule =
            RuleOn("n", "kept", loglib::BooleanCondition{.includeTrue = true, .includeFalse = true});
        mTab->session.SetHighlightRules({rule});
        mDialog->Open();

        Field<QCheckBox>("includeTrueCheckBox")->click();
        rule.condition.test = loglib::BooleanCondition{.includeTrue = false, .includeFalse = true};
        QCOMPARE(RulesOf(*mTab), std::vector{rule});

        Field<QCheckBox>("includeFalseCheckBox")->click();
        rule.condition.test = loglib::BooleanCondition{.includeTrue = false, .includeFalse = false};
        QCOMPARE(RulesOf(*mTab), std::vector{rule});
        QVERIFY(!Field<QLabel>("highlightRuleStatus")->text().isEmpty());
    }

    void TestAColumnThatIsNotInTheLogIsNamed()
    {
        mTab->session.SetHighlightRules({RuleOn("nowhere", "kept", loglib::NumberCondition{.min = 1})});
        mDialog->Open();
        QVERIFY(Field<QComboBox>("conditionColumn")->currentText().startsWith(QStringLiteral("nowhere")));
        QVERIFY(Field<QLabel>("highlightRuleStatus")->text().contains(QStringLiteral("nowhere")));
    }

    void TestTheFieldsOfARuleLineUp()
    {
        mDialog->Open();
        Click("highlightRuleNew");
        const auto left = [this](QWidget *field) { return field->mapTo(Editor(), QPoint(0, 0)).x(); };
        const auto linesUp = [&] {
            const int name = left(Field<QLineEdit>("highlightRuleName"));
            return left(Field<QComboBox>("conditionColumn")) == name && left(Field<QLineEdit>("filterText")) == name;
        };
        QTRY_VERIFY(linesUp());

        QFont larger = Editor()->font();
        larger.setPointSize(larger.pointSize() * 2);
        Editor()->setFont(larger);
        QTRY_VERIFY(linesUp());
    }

    void TestTheColumnListFollowsTheTable()
    {
        mDialog->Open();
        Click("highlightRuleNew");
        LogModel *const model = mTab->session.Model();
        const auto *const columns = Field<QComboBox>("conditionColumn");
        const QString first = columns->itemText(0);
        const QString second = columns->itemText(1);

        QVERIFY(model->MoveColumn(1, 0));
        QCOMPARE(columns->itemText(0), second);
        QCOMPARE(columns->itemText(1), first);
        // The rule still looks in the same column.
        QCOMPARE(columns->currentText(), first);

        model->Table().SetColumnHeader(0, "renamed");
        model->NotifyColumnEdited(0);
        QCOMPARE(columns->itemText(0), QStringLiteral("renamed"));
    }

    void TestAnUnfinishedRuleMatchesNoRow()
    {
        const std::vector<loglib::HighlightRule> unfinished = {
            RuleOn("s", "contains", loglib::TextCondition{.match = loglib::TextMatch::Contains}),
            RuleOn("s", "wildcard", loglib::TextCondition{.match = loglib::TextMatch::Wildcard}),
            RuleOn("s", "no pattern", loglib::TextCondition{.match = loglib::TextMatch::RegularExpression}),
            RuleOn(
                "s", "bad pattern", loglib::TextCondition{.match = loglib::TextMatch::RegularExpression, .pattern = "("}
            ),
            RuleOn("n", "number", loglib::NumberCondition{}),
            RuleOn("n", "boolean", loglib::BooleanCondition{.includeTrue = false, .includeFalse = false}),
            RuleOn("n", "time", loglib::TimeCondition{}),
            RuleOn("n", "values", loglib::EnumerationCondition{}),
        };
        std::vector<loglib::HighlightRule> rules = {AtLeastOne("finished")};
        rules.insert(rules.end(), unfinished.begin(), unfinished.end());
        mTab->session.SetHighlightRules(rules);
        mDialog->Open();

        // The last match wins, so an unfinished rule that matched would take the row from the first one.
        QTRY_COMPARE(mTab->session.Highlights()->Rules().size(), rules.size());
        QCOMPARE(mTab->session.Highlights()->LastMatchFor(0), std::nullopt);
        QCOMPARE(mTab->session.Highlights()->LastMatchFor(1), std::optional<std::size_t>{0});
        auto *const list = Editor()->findChild<QListWidget *>();
        QVERIFY(!list->item(0)->text().contains(QStringLiteral("[inactive]")));
        for (int row = 1; row < list->count(); ++row)
        {
            list->setCurrentRow(row);
            QVERIFY2(
                list->item(row)->text().contains(QStringLiteral("[inactive]")), qPrintable(list->item(row)->text())
            );
            QVERIFY(!Field<QLabel>("highlightRuleStatus")->text().isEmpty());
        }
    }

    void TestAnExactMatchWithNoTextFindsEmptyCells()
    {
        mDialog->Open();
        Click("highlightRuleNew");
        Field<QComboBox>("conditionColumn")->setCurrentIndex(1);
        auto *const match = Field<QComboBox>("textMatch");
        match->setCurrentIndex(match->findData(static_cast<int>(loglib::TextMatch::Exactly)));
        QCOMPARE(Field<QLabel>("conditionNote")->text(), QStringLiteral("Matches empty cells."));
        QCOMPARE(Field<QLabel>("highlightRuleStatus")->text(), QString());

        QTRY_COMPARE(mTab->session.Highlights()->LastMatchFor(1), std::optional<std::size_t>{0});
        QCOMPARE(mTab->session.Highlights()->LastMatchFor(0), std::nullopt);
    }

    void TestUndoChangesGoesBackToTheRulesFromWhenTheEditorShowedTheTab()
    {
        const std::vector<loglib::HighlightRule> first = {AtLeastOne("first")};
        mTab->session.SetHighlightRules(first);
        mDialog->Open();
        QVERIFY(!Field<QPushButton>("highlightRulesUndo")->isEnabled());

        Click("highlightRuleDelete");
        QVERIFY(RulesOf(*mTab).empty());
        Click("highlightRulesUndo");
        QCOMPARE(RulesOf(*mTab), first);

        // The same rules stay the target of the next undo.
        Click("highlightRuleNew");
        Click("highlightRulesUndo");
        QCOMPARE(RulesOf(*mTab), first);
    }

    void TestUndoChangesSurvivesAChangeOfTabs()
    {
        const std::vector<loglib::HighlightRule> first = {AtLeastOne("first")};
        mTab->session.SetHighlightRules(first);
        TestTab other;
        mDialog->Open();
        Click("highlightRuleNew");

        Bind(other);
        QVERIFY(!Field<QPushButton>("highlightRulesUndo")->isEnabled());
        Bind(*mTab);
        QCOMPARE(Editor()->Rules().size(), std::size_t{2});
        Click("highlightRulesUndo");
        QCOMPARE(RulesOf(*mTab), first);
    }

    void TestUndoChangesTakesTheRulesOfALoadedConfiguration()
    {
        TestTab other;
        mDialog->Open();
        Click("highlightRuleNew");
        Bind(other);

        // The configuration reaches a tab that the editor does not show at the moment.
        loglib::LogConfiguration configuration = SavedConfigurationOf(mTab->session);
        configuration.view.highlightRules = {AtLeastOne("loaded")};
        mTab->session.ApplyConfiguration(configuration, {}, LogSession::SortTime::Now);
        Bind(*mTab);

        QCOMPARE(Editor()->Rules(), configuration.view.highlightRules);
        QVERIFY(!Field<QPushButton>("highlightRulesUndo")->isEnabled());
        Click("highlightRuleNew");
        Click("highlightRulesUndo");
        QCOMPARE(RulesOf(*mTab), configuration.view.highlightRules);
    }

    void TestAClearedTabShowsNoRules()
    {
        mTab->session.SetHighlightRules({AtLeastOne("first")});
        mDialog->Open();
        mTab->session.Clear();
        QVERIFY(Editor()->Rules().empty());
        QVERIFY(!Field<QPushButton>("highlightRulesUndo")->isEnabled());
    }

    void TestClosingTheEditorEndsUndoChanges()
    {
        TestTab other;
        mDialog->Open();
        Click("highlightRuleNew");
        Bind(other);
        Click("highlightRuleNew");
        QVERIFY(Editor()->close());

        mDialog->Open();
        QVERIFY(!Field<QPushButton>("highlightRulesUndo")->isEnabled());
        Bind(*mTab);
        QCOMPARE(Editor()->Rules().size(), std::size_t{1});
        QVERIFY(!Field<QPushButton>("highlightRulesUndo")->isEnabled());
    }

    void TestTheSelectedRuleReturnsWithItsTab()
    {
        mTab->session.SetHighlightRules({AtLeastOne("first"), AtLeastOne("second")});
        TestTab other;
        mDialog->Open();
        Editor()->findChild<QListWidget *>()->setCurrentRow(1);
        Bind(other);
        Bind(*mTab);
        QCOMPARE(Editor()->findChild<QListWidget *>()->currentRow(), 1);
    }

    void TestANewRuleHasAColorAndIsNamedAfterItsText()
    {
        mDialog->Open();
        auto *const name = Field<QLineEdit>("highlightRuleName");
        auto *const text = Field<QLineEdit>("filterText");
        QVERIFY(name != nullptr && text != nullptr);

        Click("highlightRuleNew");
        QCOMPARE(name->text(), QStringLiteral("New rule"));
        QTest::keyClicks(text, QStringLiteral("time"));
        QCOMPARE(name->text(), QStringLiteral("Contains \"time\""));
        Click("highlightRuleNew");
        const std::vector<loglib::HighlightRule> &rules = RulesOf(*mTab);
        QCOMPARE(rules.size(), std::size_t{2});
        QVERIFY(rules[0].style.backgroundIndex != 0);
        QVERIFY(rules[1].style.backgroundIndex != 0);
        QVERIFY(rules[0].style.backgroundIndex != rules[1].style.backgroundIndex);
        QTest::keyClicks(text, QStringLiteral("late"));
        QVERIFY(Editor()->close());

        // The rule does not say who named it, so the name still follows the text after it was stored.
        mDialog->Open();
        QCOMPARE(name->text(), QStringLiteral("Contains \"late\""));
        QTest::keyClicks(text, QStringLiteral("r"));
        QCOMPARE(name->text(), QStringLiteral("Contains \"later\""));

        name->selectAll();
        QTest::keyClicks(name, QStringLiteral("Slow"));
        QTest::keyClicks(text, QStringLiteral("s"));
        QCOMPARE(name->text(), QStringLiteral("Slow"));
        QCOMPARE(RulesOf(*mTab)[1].name, std::string{"Slow"});
    }

    void TestARuleColorsTheRowsThatAFilterWithItsConditionShows_data()
    {
        QTest::addColumn<QString>("column");
        QTest::newRow("a time range") << QStringLiteral("time");
        QTest::newRow("a list of values") << QStringLiteral("kind");
    }

    void TestARuleColorsTheRowsThatAFilterWithItsConditionShows()
    {
        QFETCH(const QString, column);
        QByteArray lines;
        for (int row = 0; row < 40; ++row)
        {
            lines += "{\"time\":\"2026-03-01T10:00:" + QByteArray::number(row).rightJustified(2, '0') +
                     "Z\",\"kind\":\"" + (row % 3 != 0 ? "get" : "put") + "\"}\n";
        }
        TestTab tab;
        QVERIFY(tab.Open(lines));
        Bind(tab);
        mDialog->Open();

        Click("highlightRuleNew");
        auto *const columns = Field<QComboBox>("conditionColumn");
        columns->setCurrentIndex(FindColumnByKeys(*tab.Model(), {column.toStdString()}));
        if (column == QStringLiteral("kind"))
        {
            QAbstractItemModel *const values = Field<QListView>("enumValues")->model();
            values->setData(values->index(1, 0), Qt::Checked, Qt::CheckStateRole);
        }
        else
        {
            // A new rule tests the text of the first column, which this is.
            auto *const kinds = Field<QComboBox>("conditionKind");
            kinds->setCurrentIndex(kinds->findText(QStringLiteral("Time")));
            // A new rule has no limits. This starts the range after the first row.
            Field<QCheckBox>("beginUnboundedCheckBox")->setChecked(false);
            auto *const time = Field<QTimeEdit>("beginTimeEdit");
            time->setTime(time->time().addSecs(15));
        }

        const loglib::FilterCondition condition = RulesOf(tab).front().condition;
        tab.session.Filters().Set("same", {.condition = condition});
        tab.session.ApplyPendingHighlightRules();
        const int shown = tab.session.FilterProxy()->rowCount();
        QVERIFY(shown > 0 && shown < 40);
        int colored = 0;
        for (int row = 0; row < 40; ++row)
        {
            colored += tab.session.Highlights()->LastMatchFor(static_cast<std::size_t>(row)).has_value() ? 1 : 0;
        }
        QCOMPARE(colored, shown);
        for (int row = 0; row < shown; ++row)
        {
            const LogFilterModel *const filtered = tab.session.FilterProxy();
            const QModelIndex source =
                tab.session.RowOrderProxy()->mapToSource(filtered->mapToSource(filtered->index(row, 0)));
            QVERIFY(tab.session.Highlights()->LastMatchFor(static_cast<std::size_t>(source.row())).has_value());
        }
        mDialog->Bind(&mTab->session, &mTab->view);
    }

    void TestAWindowWithoutATabHasNoRules()
    {
        mDialog->Bind(nullptr, nullptr);
        mDialog->Open();
        QCOMPARE(Editor(), nullptr);
    }
};

QTEST_MAIN(HighlightRulesControllerTest)
#include "highlight_rules_controller_test.moc"
