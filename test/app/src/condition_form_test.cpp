// Tests for `ConditionForm`, in both of its uses.

#include "apptest_support.hpp"
#include "condition_fields.hpp"
#include "dialogs/condition_form.hpp"
#include "filter_conditions.hpp"
#include "models/log_model.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/filter_expression.hpp>

#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QDateEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QObject>
#include <QSignalSpy>
#include <QTest>
#include <QTimeEdit>

#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace logapp;

using namespace apptest_support;
using loglib::BooleanCondition;
using loglib::ColumnType;
using loglib::EnumerationCondition;
using loglib::FilterCondition;
using loglib::NumberCondition;
using loglib::TextCondition;
using loglib::TextMatch;
using loglib::TimeCondition;

namespace
{

/** 2026-03-01T00:00:00 UTC, the time of the first row. */
constexpr std::int64_t FIRST_TIME = 1'772'323'200'000'000;
constexpr int ROWS = 40;
constexpr std::int64_t LAST_TIME = FIRST_TIME + ((ROWS - 1) * std::int64_t{1'000'000});

/** Rows with a column of every type that a log can have. */
QByteArray TypedLines()
{
    QByteArray lines;
    for (int row = 0; row < ROWS; ++row)
    {
        const auto second = QByteArray::number(row).rightJustified(2, '0');
        lines += R"({"timestamp":"2026-03-01T00:00:)" + second + R"(Z","level":")" + (row % 2 != 0 ? "info" : "error") +
                 R"(","flag":)" + (row % 2 != 0 ? "true" : "false") + R"(,"n":)" + QByteArray::number(row) +
                 R"(,"ratio":)" + QByteArray::number(row) + R"(.5,"kind":")" + (row % 3 != 0 ? "get" : "put") +
                 R"(","msg":"message number )" + QByteArray::number(row) + "\"}\n";
    }
    return lines;
}

FilterCondition On(const char *key, decltype(FilterCondition::test) test)
{
    return {.columnKeys = {key}, .test = std::move(test)};
}

template <typename Widget> Widget *Field(const ConditionForm &form, const char *name)
{
    return form.findChild<Widget *>(QString::fromLatin1(name));
}

void Tick(const ConditionForm &form, const QString &value, bool checked)
{
    QAbstractItemModel *const values = Field<QListView>(form, "enumValues")->model();
    for (int row = 0; row < values->rowCount(); ++row)
    {
        if (values->index(row, 0).data().toString() == value)
        {
            values->setData(values->index(row, 0), checked ? Qt::Checked : Qt::Unchecked, Qt::CheckStateRole);
            return;
        }
    }
    QFAIL(qPrintable(QStringLiteral("no value \"%1\" in the list").arg(value)));
}

constexpr ConditionForm::Use USES[] = {ConditionForm::Use::Filter, ConditionForm::Use::HighlightRule};

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ConditionFormTest : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<TestTab> mTab;

    [[nodiscard]] const LogModel &Model() const
    {
        return *mTab->Model();
    }

    [[nodiscard]] int Column(const char *key) const
    {
        return FindColumnByKeys(Model(), {key});
    }

    [[nodiscard]] ColumnType TypeOf(const char *key) const
    {
        return Model().Layout().Columns()[static_cast<std::size_t>(Column(key))].type;
    }

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mTab = std::make_unique<TestTab>();
        QVERIFY(mTab->Open(TypedLines()));
        QCOMPARE(TypeOf("timestamp"), ColumnType::Time);
        QCOMPARE(TypeOf("level"), ColumnType::Level);
        QCOMPARE(TypeOf("flag"), ColumnType::Boolean);
        QCOMPARE(TypeOf("n"), ColumnType::Integer);
        QCOMPARE(TypeOf("ratio"), ColumnType::Floating);
        QCOMPARE(TypeOf("kind"), ColumnType::Enumeration);
        QCOMPARE(TypeOf("msg"), ColumnType::String);
    }

    void cleanup()
    {
        mTab.reset();
    }

    void TestAConditionIsKeptAsItWasGiven()
    {
        const std::vector<std::pair<const char *, FilterCondition>> conditions{
            {"contains", On("msg", TextCondition{.match = TextMatch::Contains, .pattern = "message"})},
            {"exactly nothing", On("msg", TextCondition{.match = TextMatch::Exactly, .pattern = ""})},
            {"wildcard", On("msg", TextCondition{.match = TextMatch::Wildcard, .pattern = "m*"})},
            {"bad pattern", On("msg", TextCondition{.match = TextMatch::RegularExpression, .pattern = "("})},
            {"microseconds", On("timestamp", TimeCondition{.begin = FIRST_TIME + 123, .end = LAST_TIME + 456})},
            {"no end", On("timestamp", TimeCondition{.begin = FIRST_TIME + 1, .end = std::nullopt})},
            {"no start", On("timestamp", TimeCondition{.begin = std::nullopt, .end = LAST_TIME})},
            {"end first", On("timestamp", TimeCondition{.begin = LAST_TIME, .end = FIRST_TIME})},
            {"seven decimals", On("ratio", NumberCondition{.min = 1.2345678, .max = std::nullopt})},
            {"several keys", {.columnKeys = {"n", "n"}, .test = NumberCondition{.min = 1.0, .max = 2.0}}},
            {"a level", On("level", EnumerationCondition{.values = {"Info"}, .exactValues = false})},
            {"a spelling", On("level", EnumerationCondition{.values = {"info"}, .exactValues = true})},
            {"a missing value", On("kind", EnumerationCondition{.values = {"get", "gone"}, .exactValues = false})},
            {"a boolean", On("flag", BooleanCondition{.includeTrue = false, .includeFalse = true})},
            {"a missing column", On("nowhere", NumberCondition{.min = 1.0, .max = std::nullopt})},
            {"no column", {.columnKeys = {}, .test = TextCondition{.match = TextMatch::Contains, .pattern = "x"}}},
            {"text of a number", On("n", TextCondition{.match = TextMatch::Contains, .pattern = "1"})},
            {"number of a text", On("msg", NumberCondition{.min = 1.0, .max = std::nullopt})},
            {"values of a text", On("msg", EnumerationCondition{.values = {"x"}, .exactValues = false})},
        };
        for (const ConditionForm::Use use : USES)
        {
            ConditionForm form(Model(), use, nullptr);
            const QSignalSpy changed(&form, &ConditionForm::changed);
            form.show();
            for (const auto &[name, condition] : conditions)
            {
                form.SetCondition(condition);
                QCoreApplication::processEvents();
                QVERIFY2(form.Condition() == condition, name);
                QVERIFY2(changed.isEmpty(), name);
            }
        }
    }

    void TestAnEditChangesOnlyThePartThatWasEdited()
    {
        ConditionForm form(Model(), ConditionForm::Use::Filter, nullptr);
        const QSignalSpy changed(&form, &ConditionForm::changed);

        form.SetCondition({.columnKeys = {"n", "n"}, .test = NumberCondition{.min = 1.2345678, .max = 9.0}});
        Field<QLineEdit>(form, "numberMax")->setText(QStringLiteral("5"));
        QVERIFY(
            form.Condition() ==
            (FilterCondition{.columnKeys = {"n", "n"}, .test = NumberCondition{.min = 1.2345678, .max = 5.0}})
        );
        QCOMPARE(changed.count(), 1);

        form.SetCondition(On("timestamp", TimeCondition{.begin = FIRST_TIME + 123, .end = LAST_TIME + 456}));
        auto *const endTime = Field<QTimeEdit>(form, "endTimeEdit");
        endTime->setTime(endTime->time().addSecs(-1));
        const auto &times = std::get<TimeCondition>(form.Condition().test);
        QVERIFY(times.begin == FIRST_TIME + 123);
        QVERIFY(times.end == LAST_TIME - 1'000'000);

        form.SetCondition(On("kind", EnumerationCondition{.values = {"get", "gone"}, .exactValues = false}));
        Tick(form, QStringLiteral("put"), true);
        const auto &values = std::get<EnumerationCondition>(form.Condition().test);
        QVERIFY((values.values == std::vector<std::string>{"get", "put", "gone"}));
    }

    void TestANewLimitHasTheExactTimeThatItShows()
    {
        // The last row is 678 microseconds after the millisecond that the fields show.
        TestTab tab;
        QVERIFY(tab.Open(R"({"timestamp":"2026-03-01T00:00:00.000123Z","msg":"first"}
{"timestamp":"2026-03-01T00:00:39.000678Z","msg":"last"}
)"));
        ConditionForm form(*tab.Model(), ConditionForm::Use::HighlightRule, nullptr);
        form.PickColumn(FindColumnByKeys(*tab.Model(), {"timestamp"}));
        Field<QCheckBox>(form, "endUnboundedCheckBox")->setChecked(false);
        QVERIFY(form.Condition() == On("timestamp", TimeCondition{.begin = std::nullopt, .end = LAST_TIME + 678}));
        Field<QCheckBox>(form, "beginUnboundedCheckBox")->setChecked(false);
        QVERIFY(form.Condition() == On("timestamp", TimeCondition{.begin = FIRST_TIME + 123, .end = LAST_TIME + 678}));
    }

    void TestPickingAColumnStartsATestOfItsKind()
    {
        ConditionForm filter(Model(), ConditionForm::Use::Filter, nullptr);
        ConditionForm rule(Model(), ConditionForm::Use::HighlightRule, nullptr);
        QSignalSpy changed(&filter, &ConditionForm::changed);
        auto *const column = Field<QComboBox>(filter, "conditionColumn");

        column->setCurrentIndex(Column("msg"));
        changed.clear();
        column->setCurrentIndex(Column("timestamp"));
        QVERIFY(filter.Condition() == On("timestamp", TimeCondition{.begin = FIRST_TIME, .end = LAST_TIME}));
        QCOMPARE(changed.count(), 1);
        // A new rule would color every row at once if it started like that.
        rule.PickColumn(Column("timestamp"));
        QVERIFY(rule.Condition() == On("timestamp", TimeCondition{}));

        column->setCurrentIndex(Column("msg"));
        Field<QLineEdit>(filter, "filterText")->setText(QStringLiteral("number"));
        column->setCurrentIndex(Column("n"));
        QVERIFY(std::holds_alternative<NumberCondition>(filter.Condition().test));
        column->setCurrentIndex(Column("flag"));
        QVERIFY(std::holds_alternative<BooleanCondition>(filter.Condition().test));
        column->setCurrentIndex(Column("level"));
        QVERIFY(std::holds_alternative<EnumerationCondition>(filter.Condition().test));
    }

    void TestEachMistakeHasAProblemUntilItIsPutRight()
    {
        ConditionForm form(Model(), ConditionForm::Use::Filter, nullptr);
        const auto refused = [&form](const FilterCondition &condition) {
            form.SetCondition(condition);
            return !form.Problem().isEmpty();
        };

        QVERIFY(refused({}));
        form.PickColumn(Column("msg"));
        QVERIFY(!form.Problem().isEmpty());
        Field<QLineEdit>(form, "filterText")->setText(QStringLiteral("x"));
        QCOMPARE(form.Problem(), QString());

        QVERIFY(refused(On("nowhere", TextCondition{.match = TextMatch::Contains, .pattern = "x"})));
        QVERIFY(form.Problem().contains(QStringLiteral("nowhere")));
        Field<QComboBox>(form, "conditionColumn")->setCurrentIndex(Column("msg"));
        QCOMPARE(form.Problem(), QString());

        QVERIFY(refused(On("msg", TextCondition{.match = TextMatch::RegularExpression, .pattern = "("})));
        Field<QLineEdit>(form, "filterText")->setText(QStringLiteral("()"));
        QCOMPARE(form.Problem(), QString());

        QVERIFY(refused(On("timestamp", TimeCondition{})));
        Field<QCheckBox>(form, "beginUnboundedCheckBox")->setChecked(false);
        QCOMPARE(form.Problem(), QString());

        QVERIFY(refused(On("timestamp", TimeCondition{.begin = LAST_TIME, .end = FIRST_TIME})));
        auto *const endDate = Field<QDateEdit>(form, "endDateEdit");
        endDate->setDate(endDate->date().addDays(1));
        QCOMPARE(form.Problem(), QString());

        QVERIFY(refused(On("n", NumberCondition{})));
        Field<QLineEdit>(form, "numberMin")->setText(QStringLiteral("5"));
        QCOMPARE(form.Problem(), QString());
        Field<QLineEdit>(form, "numberMax")->setText(QStringLiteral("1"));
        QVERIFY(!form.Problem().isEmpty());
        // Not a number yet, as while the user types an exponent.
        Field<QLineEdit>(form, "numberMax")->setText(QStringLiteral("1e"));
        QVERIFY(form.Problem().contains(QStringLiteral("1e")));
        Field<QLineEdit>(form, "numberMax")->setText(QStringLiteral("1e3"));
        QCOMPARE(form.Problem(), QString());

        QVERIFY(refused(On("kind", EnumerationCondition{})));
        Tick(form, QStringLiteral("get"), true);
        QCOMPARE(form.Problem(), QString());

        QVERIFY(refused(On("flag", BooleanCondition{.includeTrue = false, .includeFalse = false})));
        Field<QCheckBox>(form, "includeTrueCheckBox")->setChecked(true);
        QCOMPARE(form.Problem(), QString());

        QVERIFY(refused(On("msg", NumberCondition{.min = 1.0, .max = std::nullopt})));
        Field<QComboBox>(form, "conditionColumn")->setCurrentIndex(Column("n"));
        QCOMPARE(form.Problem(), QString());
    }

    void TestOnlyARuleCanTestTheTextOfATypedColumn()
    {
        ConditionForm filter(Model(), ConditionForm::Use::Filter, nullptr);
        ConditionForm rule(Model(), ConditionForm::Use::HighlightRule, nullptr);
        for (const char *key : {"timestamp", "level", "flag", "n", "ratio", "kind", "msg"})
        {
            const FilterCondition text = On(key, TextCondition{.match = TextMatch::Contains, .pattern = "e"});
            filter.SetCondition(text);
            rule.SetCondition(text);
            QVERIFY2(rule.Problem().isEmpty(), key);
            const bool isText = TypeOf(key) == ColumnType::String;
            QVERIFY2(filter.Problem().isEmpty() == isText, key);
            QVERIFY2(Field<QComboBox>(filter, "conditionKind")->isHidden(), key);
            QVERIFY2(Field<QComboBox>(rule, "conditionKind")->isHidden() == isText, key);
        }

        // The other kind of the column is one choice away, and starts a new test.
        const QSignalSpy changed(&rule, &ConditionForm::changed);
        rule.SetCondition(On("n", TextCondition{.match = TextMatch::Contains, .pattern = "1"}));
        auto *const kinds = Field<QComboBox>(rule, "conditionKind");
        QCOMPARE(kinds->currentText(), QStringLiteral("Text"));
        kinds->setCurrentIndex(kinds->findText(QStringLiteral("Number")));
        QVERIFY(rule.Condition() == On("n", NumberCondition{}));
        QCOMPARE(changed.count(), 1);
    }

    void TestWhatTheLogDoesNotHaveStaysAndIsNamed()
    {
        ConditionForm form(Model(), ConditionForm::Use::Filter, nullptr);
        form.SetCondition(On("nowhere", NumberCondition{.min = 1.0, .max = std::nullopt}));
        QCOMPARE(Field<QComboBox>(form, "conditionColumn")->currentText(), QStringLiteral("nowhere (not in this log)"));
        QCOMPARE(FieldText(form, "numberMin"), QStringLiteral("1"));

        form.SetCondition(On("kind", EnumerationCondition{.values = {"gone"}, .exactValues = false}));
        QCOMPARE(TickedValues(form), QStringList{QStringLiteral("gone (not in this log)")});
    }

    void TestExactlyWithoutTextFindsEmptyCells()
    {
        for (const ConditionForm::Use use : USES)
        {
            ConditionForm form(Model(), use, nullptr);
            form.SetCondition(On("msg", TextCondition{.match = TextMatch::Exactly, .pattern = ""}));
            const auto *const note = Field<QLabel>(form, "conditionNote");
            QCOMPARE(form.Problem(), QString());
            QCOMPARE(note->text(), QStringLiteral("Matches empty cells."));
            QVERIFY(!note->isHidden());
            Field<QLineEdit>(form, "filterText")->setText(QStringLiteral("x"));
            QVERIFY(note->isHidden());
        }
    }

    void TestARuleThatCanMatchATextColumnHasNoProblem()
    {
        ConditionForm filter(Model(), ConditionForm::Use::Filter, nullptr);
        ConditionForm rule(Model(), ConditionForm::Use::HighlightRule, nullptr);
        // As after a live log turned a list of values into text. The rule compares the text then.
        const FilterCondition values = On("msg", EnumerationCondition{.values = {"message number 1"}});
        filter.SetCondition(values);
        rule.SetCondition(values);
        QVERIFY(!filter.Problem().isEmpty());
        QCOMPARE(rule.Problem(), QString());
        rule.SetCondition(On("msg", NumberCondition{.min = 1.0, .max = std::nullopt}));
        QVERIFY(!rule.Problem().isEmpty());
    }

    void TestNewValuesOfALiveLogAreOfferedAfterTheListedOnes()
    {
        TestTab live;
        LogModel &model = *live.Model();
        LevelStream stream(model);
        stream.Append({"info", "audit", "access"});
        QCOMPARE(stream.Type(), ColumnType::Enumeration);

        ConditionForm form(model, ConditionForm::Use::HighlightRule, nullptr);
        const QSignalSpy changed(&form, &ConditionForm::changed);
        const FilterCondition condition =
            On("level", EnumerationCondition{.values = {"audit", "zulu"}, .exactValues = true});
        form.SetCondition(condition);
        const auto offered = [&form] {
            const QAbstractItemModel *const values = Field<QListView>(form, "enumValues")->model();
            QStringList texts;
            for (int row = 0; row < values->rowCount(); ++row)
            {
                texts.append(values->index(row, 0).data().toString());
            }
            return texts;
        };
        QCOMPARE(offered(), QStringList({"access", "audit", "info", "zulu (not in this log)"}));

        stream.Append({"zulu", "", "backup", "info"});
        QCOMPARE(offered(), QStringList({"access", "audit", "info", "zulu", "(empty)", "backup"}));
        QCOMPARE(TickedValues(form), QStringList({"audit", "zulu"}));
        QVERIFY(form.Condition() == condition);
        QVERIFY(changed.isEmpty());

        // What the user searches for stays too.
        Field<QLineEdit>(form, "enumSearchEdit")->setText(QStringLiteral("ac"));
        stream.Append({"accept"});
        QCOMPARE(offered(), QStringList({"access", "backup", "accept"}));
        model.EndStreaming(false);
    }

    void TestTheConditionStaysWhileALiveLogChanges()
    {
        TestTab live;
        LogModel &model = *live.Model();
        LevelStream stream(model);
        stream.Append({"info", "warn", "info"});
        QCOMPARE(stream.Type(), ColumnType::Level);

        ConditionForm levels(model, ConditionForm::Use::Filter, nullptr);
        ConditionForm numbers(model, ConditionForm::Use::Filter, nullptr);
        const QSignalSpy changed(&levels, &ConditionForm::changed);
        const FilterCondition condition = On("level", EnumerationCondition{.values = {"Info"}, .exactValues = false});
        levels.SetCondition(condition);
        numbers.SetCondition(On("msg", NumberCondition{}));
        // The user is in the middle of a number.
        Field<QLineEdit>(numbers, "numberMin")->setText(QStringLiteral("1e"));

        stream.Append({"access", "audit"});
        QCOMPARE(stream.Type(), ColumnType::Enumeration);
        stream.Append({"info"}, "extra");
        QVERIFY(FindColumnByKeys(model, {"extra"}) >= 0);

        QVERIFY(levels.Condition() == condition);
        QVERIFY(changed.isEmpty());
        QCOMPARE(TickedValues(levels), QStringList{QStringLiteral("info")});
        QCOMPARE(Field<QComboBox>(levels, "conditionColumn")->count(), model.columnCount());
        QCOMPARE(FieldText(numbers, "numberMin"), QStringLiteral("1e"));
        model.EndStreaming(false);
    }
};

QTEST_MAIN(ConditionFormTest)
#include "condition_form_test.moc"
