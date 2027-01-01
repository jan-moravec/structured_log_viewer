/** Tests for the menus and dialogs that change the filters of the selected tab. */

#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/filter_editor.hpp"
#include "filter_conditions.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/session_filters.hpp"
#include "session_edits.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "window/filter_controller.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/log_value.hpp>

#include <QAction>
#include <QByteArray>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFont>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QWidget>

#include <cstddef>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace apptest_support;

namespace
{

constexpr auto LINES = R"({"time":"2024-05-01T10:00:00Z","n":1,"flag":true,"msg":"one"}
{"time":"2024-05-01T10:00:01Z","n":2,"flag":false,"msg":"two"}
{"time":"2024-05-01T10:00:02Z","n":3,"flag":true,"msg":"three"}
)";

loglib::TextCondition Contains(const char *text)
{
    return {.match = loglib::TextMatch::Contains, .pattern = text};
}

QStringList Texts(const QMenu &menu)
{
    QStringList texts;
    for (const QAction *action : menu.actions())
    {
        if (!action->isSeparator())
        {
            texts.append(action->text());
        }
    }
    return texts;
}

QAction *Entry(const QMenu &menu, const QString &start)
{
    for (QAction *action : menu.actions())
    {
        if (action->text().startsWith(start))
        {
            return action;
        }
    }
    return nullptr;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class FilterControllerTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] int Column(const char *key) const
    {
        return FindColumnByKeys(*mTab->session.Model(), {key});
    }

    [[nodiscard]] FilterEditor *Editor() const
    {
        const QList<FilterEditor *> editors = mWindow->findChildren<FilterEditor *>();
        return editors.isEmpty() ? nullptr : editors.back();
    }

    [[nodiscard]] int ShownRows() const
    {
        return mTab->session.FilterProxy()->rowCount();
    }

    /** Follows a file with 40 rows, whose levels are info and warn in turn. */
    [[nodiscard]] bool FollowLevels()
    {
        QByteArray lines;
        for (int i = 0; i < 20; ++i)
        {
            lines += "{\"level\":\"info\"}\n{\"level\":\"warn\"}\n";
        }
        mTab.emplace();
        if (!mTab->Follow(lines) || !QTest::qWaitFor([this] { return mTab->Model()->rowCount() == 40; }))
        {
            return false;
        }
        mFilters->Bind(&mTab->session);
        return mTab->Model()->Layout().Columns().at(static_cast<std::size_t>(Column("level"))).type ==
               loglib::ColumnType::Level;
    }

    /** A condition on the column with a key, which the log need not have. */
    [[nodiscard]] static loglib::FilterCondition Condition(const char *key, loglib::TextCondition test)
    {
        return {.columnKeys = {key}, .test = std::move(test)};
    }

    [[nodiscard]] QString HeaderTooltip(const char *key) const
    {
        return mTab->Model()->headerData(Column(key), Qt::Horizontal, Qt::ToolTipRole).toString();
    }

    std::optional<TestTab> mTab;
    std::optional<QWidget> mWindow;
    std::optional<QMenu> mFiltersMenu;
    QAction *mClearAll = nullptr;
    FilterController *mFilters = nullptr;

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
        mFiltersMenu.emplace();
        mClearAll = mFiltersMenu->addAction(QStringLiteral("Clear"));
        mFilters = new FilterController(&*mFiltersMenu, mClearAll, Services().theme, &*mWindow);
        mFilters->Bind(&mTab->session);
    }

    void cleanup()
    {
        mWindow.reset();
        mFiltersMenu.reset();
        mTab.reset();
    }

    void TestFiltersMenuListsTheFiltersOfTheTab()
    {
        QVERIFY(!mClearAll->isEnabled());
        SetFilter(&mTab->session, QStringLiteral("a"), Column("msg"), Contains("t"));
        SetFilter(&mTab->session, QStringLiteral("b"), Column("n"), loglib::NumberCondition{.min = 3});
        QCOMPARE(
            Texts(*mFiltersMenu),
            (QStringList{QStringLiteral("Clear"), QStringLiteral("t"), QStringLiteral("[3, +inf]")})
        );
        QVERIFY(mClearAll->isEnabled());

        TestTab other;
        QVERIFY(other.Open(LINES));
        mFilters->Bind(&other.session);
        QCOMPARE(Texts(*mFiltersMenu), QStringList{QStringLiteral("Clear")});
        mFilters->Bind(&mTab->session);
        QCOMPARE(mFiltersMenu->actions().size(), 3);

        mClearAll->trigger();
        QCOMPARE(Texts(*mFiltersMenu), QStringList{QStringLiteral("Clear")});
        QCOMPARE(ShownRows(), 3);
    }

    void TestFilterSubmenuRemovesTheFilter()
    {
        SetFilter(&mTab->session, QStringLiteral("a"), Column("msg"), Contains("t"));
        QCOMPARE(ShownRows(), 2);
        Entry(*Entry(*mFiltersMenu, QStringLiteral("t"))->menu(), QStringLiteral("Remove"))->trigger();
        QCOMPARE(ShownRows(), 3);
    }

    void TestAddMenuOffersTheVisibleColumns()
    {
        mTab->Model()->Table().SetColumnVisible(static_cast<std::size_t>(Column("flag")), false);
        QMenu menu;
        mFilters->FillAddMenu(&menu);
        QCOMPARE(menu.actions().size(), 3);
        QVERIFY(Entry(menu, QStringLiteral("Add Filter on \"flag\"")) == nullptr);

        // The column moves while the menu is open.
        QAction *const add = Entry(menu, QStringLiteral("Add Filter on \"msg\""));
        QVERIFY(add != nullptr);
        mTab->Model()->MoveColumn(Column("msg"), 0);
        add->trigger();
        QVERIFY(Editor() != nullptr);
        QCOMPARE(Editor()->GetRowToFilter(), Column("msg"));
    }

    void TestRemoveMenuListsFiltersByColumn()
    {
        QMenu menu;
        mFilters->FillRemoveMenu(&menu);
        QCOMPARE(Texts(menu), QStringList{QStringLiteral("(no filters)")});

        SetFilter(&mTab->session, QStringLiteral("a"), Column("msg"), Contains("b"));
        SetFilter(&mTab->session, QStringLiteral("b"), Column("msg"), Contains("a"));
        SetFilter(&mTab->session, QStringLiteral("c"), Column("n"), loglib::NumberCondition{.max = 5});
        mFilters->FillRemoveMenu(&menu);
        QStringList expected{QStringLiteral("Remove \"msg\": a"), QStringLiteral("Remove \"msg\": b")};
        expected.insert(Column("n") < Column("msg") ? 0 : 2, QStringLiteral("Remove \"n\": [-inf, 5]"));
        QCOMPARE(Texts(menu), expected);

        Entry(menu, QStringLiteral("Remove \"msg\": a"))->trigger();
        QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{2});
    }

    void TestTimeEntriesHideTheRowsOnOneSide()
    {
        QMenu menu;
        mFilters->AppendTimeEntries(&menu, 1);
        QCOMPARE(Texts(menu).size(), 2);
        Entry(menu, QStringLiteral("Show Only Newer"))->trigger();
        QCOMPARE(ShownRows(), 2);
        Entry(menu, QStringLiteral("Show Only Older"))->trigger();
        QCOMPARE(ShownRows(), 1);
    }

    void TestShowOnlyValueFiltersEveryColumnType()
    {
        // The values of kind repeat, so its column becomes an enumeration.
        QString lines;
        for (int i = 0; i < 40; ++i)
        {
            lines += QStringLiteral(
                         R"({"time":"2024-05-01T10:00:%1Z","flag":%2,"n":%3,"part":%4,"level":"%5",)"
                         R"("kind":"%6","msg":"text & %7\nmore"})"
                     )
                         .arg(i + 10)
                         .arg(i % 2 == 0 ? QStringLiteral("true") : QStringLiteral("false"))
                         .arg(i % 4)
                         .arg((i % 5) + 0.5)
                         .arg(i % 8 == 0 ? QStringLiteral("ERROR") : QStringLiteral("INFO"))
                         .arg(i % 2 == 0 ? QStringLiteral("web") : QStringLiteral("db"))
                         .arg(i) +
                     QLatin1Char('\n');
        }
        mTab.emplace();
        QVERIFY(mTab->Open(lines.toUtf8()));
        mFilters->Bind(&mTab->session);

        using loglib::ColumnType;
        const std::vector<std::tuple<const char *, ColumnType, QString, int>> cases{
            {"flag", ColumnType::Boolean, QStringLiteral("true"), 20},
            {"n", ColumnType::Integer, QStringLiteral("0"), 10},
            {"part", ColumnType::Floating, QStringLiteral("0.5"), 8},
            {"level", ColumnType::Level, QStringLiteral("ERROR"), 5},
            {"kind", ColumnType::Enumeration, QStringLiteral("web"), 20},
            {"msg", ColumnType::String, QStringLiteral("text && 0 more"), 1},
        };
        for (const auto &[key, type, text, rows] : cases)
        {
            const int column = Column(key);
            QVERIFY2(mTab->Model()->Layout().Columns().at(static_cast<std::size_t>(column)).type == type, key);
            QMenu menu;
            mFilters->AppendValueEntries(&menu, 0, column);
            QCOMPARE(
                Texts(menu),
                (QStringList{QStringLiteral("Show Only \"%1\"").arg(text), QStringLiteral("Hide \"%1\"").arg(text)})
            );
            menu.actions().at(1)->trigger();
            QCOMPARE(ShownRows(), rows);
            QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{1});
            mTab->session.Filters().Clear();
            menu.actions().at(2)->trigger();
            QCOMPARE(ShownRows(), 40 - rows);
            QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{1});
            QVERIFY(mTab->session.Filters().ById().begin()->second.hidesMatches);
            mTab->session.Filters().Clear();
        }
        // Newer and Older are for times.
        QMenu menu;
        mFilters->AppendValueEntries(&menu, 0, Column("time"));
        QVERIFY(menu.isEmpty());
    }

    void TestLongAndEmptyValues()
    {
        mTab.emplace();
        QVERIFY(mTab->Open("{\"msg\":\"" + QByteArray(100, 'x') + "\"}\n{\"msg\":\"\"}\n{\"other\":1}\n"));
        mFilters->Bind(&mTab->session);
        QMenu menu;
        mFilters->AppendValueEntries(&menu, 0, Column("msg"));
        QCOMPARE(Texts(menu).front(), QStringLiteral("Show Only \"%1\u2026\"").arg(QString(39, QLatin1Char('x'))));
        Entry(menu, QStringLiteral("Show Only"))->trigger();
        QCOMPARE(ShownRows(), 1);
        mTab->session.Filters().Clear();

        menu.clear();
        mFilters->AppendValueEntries(&menu, 1, Column("msg"));
        mFilters->AppendValueEntries(&menu, 2, Column("msg"));
        mFilters->AppendValueEntries(&menu, 5, Column("msg"));
        QVERIFY(menu.isEmpty());
    }

    void TestDisabledFilterStaysInTheMenuAndInTheFile()
    {
        SetFilter(&mTab->session, QStringLiteral("a"), Column("n"), loglib::NumberCondition{.max = 1});
        const int shown = ShownRows();
        QVERIFY(shown < 3);
        const auto enabled = [this] -> QAction * {
            for (const QAction *const entry : mFiltersMenu->actions())
            {
                if (mTab->session.Filters().Order().front() == entry->data().toString().toStdString())
                {
                    return Entry(*entry->menu(), QStringLiteral("Enabled"));
                }
            }
            return nullptr;
        };
        QVERIFY(enabled()->isChecked());
        enabled()->trigger();
        QCOMPARE(ShownRows(), 3);
        QVERIFY(!enabled()->isChecked());
        QVERIFY(mClearAll->isEnabled());
        QVERIFY(mTab->session.HasUnsavedChanges());

        // The advanced editor does not show it, so it cannot remove it.
        mTab->session.Filters().SetExpression({});
        QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{1});

        const std::string saved = loglib::SerializeConfiguration(SavedConfigurationOf(mTab->session));
        QVERIFY(saved.contains("disabledFilters"));
        mTab->session.Filters().Clear();
        QVERIFY(mTab->session.View().disabledFilters.empty());
        ApplyView(mTab->session, loglib::ParseConfiguration(saved).view);
        QVERIFY(mTab->session.Filters().Restore().empty());
        QCOMPARE(ShownRows(), 3);
        QVERIFY(!enabled()->isChecked());
        enabled()->trigger();
        QCOMPARE(ShownRows(), shown);
        QVERIFY(mTab->session.View().disabledFilters.empty());
    }

    void TestHideValueKeepsTheOtherFilters()
    {
        SetFilter(&mTab->session, QStringLiteral("a"), Column("n"), loglib::NumberCondition{.max = 2});
        QCOMPARE(ShownRows(), 2);
        QMenu first;
        mFilters->AppendValueEntries(&first, 0, Column("msg"));
        Entry(first, QStringLiteral("Hide \"one\""))->trigger();
        QCOMPARE(ShownRows(), 1);
        QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{2});
        QMenu second;
        mFilters->AppendValueEntries(&second, 1, Column("msg"));
        Entry(second, QStringLiteral("Hide \"two\""))->trigger();
        QCOMPARE(ShownRows(), 0);
        QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{3});
        mTab->session.Filters().Remove("a");
        QCOMPARE(ShownRows(), 1);
        QVERIFY(mClearAll->isEnabled());
        mClearAll->trigger();
        QCOMPARE(ShownRows(), 3);
    }

    /** A new spelling of a level makes its dictionary grow, and the filter has to be compiled again for it. */
    void TestHiddenLevelAlsoHidesASpellingThatArrivesLater()
    {
        QVERIFY(FollowLevels());
        QMenu menu;
        mFilters->AppendValueEntries(&menu, 1, Column("level"));
        Entry(menu, QStringLiteral("Hide "))->trigger();
        QCOMPARE(ShownRows(), 20);
        QVERIFY(mTab->Append(QStringLiteral("tail.jsonl"), "{\"level\":\"WARNING\"}\n"));
        QTRY_COMPARE(mTab->Model()->rowCount(), 41);
        QCOMPARE(ShownRows(), 20);
    }

    void TestLevelInsideAnOrAlsoFindsASpellingThatArrivesLater()
    {
        QVERIFY(FollowLevels());
        const loglib::FilterCondition warnings =
            FilterOn(*mTab->Model(), Column("level"), Values({QStringLiteral("Warn")}));
        const loglib::FilterCondition fatal =
            FilterOn(*mTab->Model(), Column("level"), Values({QStringLiteral("Fatal")}));
        mTab->session.Filters().SetExpression(loglib::MakeOr({loglib::MakeLeaf(warnings), loglib::MakeLeaf(fatal)}));
        QCOMPARE(ShownRows(), 20);
        QVERIFY(mTab->Append(QStringLiteral("tail.jsonl"), "{\"level\":\"WARNING\"}\n"));
        QTRY_COMPARE(mTab->Model()->rowCount(), 41);
        QCOMPARE(ShownRows(), 21);
    }

    void TestHiddenValueIsListedLikeAnyFilter()
    {
        QMenu cell;
        mFilters->AppendValueEntries(&cell, 0, Column("msg"));
        Entry(cell, QStringLiteral("Hide \"one\""))->trigger();
        QCOMPARE(ShownRows(), 2);
        QCOMPARE(Texts(*mFiltersMenu), (QStringList{QStringLiteral("Clear"), QStringLiteral("not one")}));
        QVERIFY(HeaderTooltip("msg").contains(QStringLiteral("not one")));

        QMenu *const submenu = Entry(*mFiltersMenu, QStringLiteral("not one"))->menu();
        Entry(*submenu, QStringLiteral("Enabled"))->trigger();
        QCOMPARE(ShownRows(), 3);
        QVERIFY(!HeaderTooltip("msg").contains(QStringLiteral("not one")));

        QMenu remove;
        mFilters->FillRemoveMenu(&remove);
        QCOMPARE(Texts(remove), QStringList{QStringLiteral("Remove \"msg\": not one")});
        remove.actions().front()->trigger();
        QVERIFY(mTab->session.Filters().ById().empty());
        QCOMPARE(Texts(*mFiltersMenu), QStringList{QStringLiteral("Clear")});
    }

    void TestHiddenValueThatIsOffStillHidesAfterSaveAndLoad()
    {
        QMenu cell;
        mFilters->AppendValueEntries(&cell, 0, Column("msg"));
        Entry(cell, QStringLiteral("Hide \"one\""))->trigger();
        mTab->session.Filters().SetEnabled(mTab->session.Filters().Order().front(), false);
        const std::string saved = loglib::SerializeConfiguration(SavedConfigurationOf(mTab->session));
        mTab->session.Filters().Clear();
        ApplyView(mTab->session, loglib::ParseConfiguration(saved).view);
        QVERIFY(mTab->session.Filters().Restore().empty());
        QCOMPARE(ShownRows(), 3);
        QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{1});
        QVERIFY(mTab->session.Filters().ById().begin()->second.hidesMatches);
        mTab->session.Filters().SetEnabled(mTab->session.Filters().Order().front(), true);
        QCOMPARE(ShownRows(), 2);
    }

    /** A session file can hold a negated condition without a filter of the menu having written it. */
    void TestNegatedConditionOfASavedViewIsListed()
    {
        loglib::SessionView view;
        view.expression = loglib::MakeAnd({loglib::MakeNot(loglib::MakeLeaf(Condition("msg", Contains("one"))))});
        ApplyView(mTab->session, view);
        QVERIFY(mTab->session.Filters().Restore().empty());
        QCOMPARE(ShownRows(), 2);
        QCOMPARE(Texts(*mFiltersMenu), (QStringList{QStringLiteral("Clear"), QStringLiteral("not one")}));
    }

    void TestNegatedConditionOnAMissingColumnIsKept()
    {
        const loglib::FilterExpression hidden = loglib::MakeNot(loglib::MakeLeaf(Condition("gone", Contains("x"))));
        loglib::SessionView view;
        view.expression = loglib::MakeAnd({hidden});
        ApplyView(mTab->session, view);
        QVERIFY(mTab->session.Filters().Restore().empty());
        QVERIFY(mTab->session.Filters().ById().empty());
        QVERIFY(mTab->session.Filters().HasAdvancedConditions());

        // The advanced editor hands the expression back as it is.
        mTab->session.Filters().SetExpression(mTab->session.View().expression);
        QVERIFY(mTab->session.Filters().HasAdvancedConditions());
        mTab->session.Filters().SetExpression(hidden);
        QVERIFY(mTab->session.Filters().HasAdvancedConditions());
        QVERIFY(loglib::SerializeConfiguration(SavedConfigurationOf(mTab->session)).contains("gone"));
    }

    void TestAnOrIsListedAsAnAdvancedCondition()
    {
        mTab->session.Filters().SetExpression(
            loglib::MakeOr({
                loglib::MakeLeaf(Condition("msg", Contains("one"))),
                loglib::MakeLeaf(Condition("msg", Contains("two"))),
            })
        );
        QCOMPARE(
            Texts(*mFiltersMenu), (QStringList{QStringLiteral("Clear"), QStringLiteral("Advanced Condition\u2026")})
        );
        QMenu menu;
        mFilters->FillRemoveMenu(&menu);
        QCOMPARE(Texts(menu), QStringList{QStringLiteral("Remove Advanced Conditions")});
        menu.actions().front()->trigger();
        QCOMPARE(ShownRows(), 3);
        QCOMPARE(Texts(*mFiltersMenu), QStringList{QStringLiteral("Clear")});
    }

    void TestEditingAHiddenValueKeepsItHidden()
    {
        QMenu cell;
        mFilters->AppendValueEntries(&cell, 0, Column("msg"));
        Entry(cell, QStringLiteral("Hide \"one\""))->trigger();
        const QString id = QString::fromStdString(mTab->session.Filters().Order().front());
        mFilters->EditFilter(id);
        FilterEditor *const editor = Editor();
        QVERIFY(editor != nullptr);
        auto *const effect = editor->findChild<QComboBox *>(QStringLiteral("filterEffectCombo"));
        QVERIFY(effect != nullptr);
        QCOMPARE(effect->currentText(), QStringLiteral("Hide"));
        editor->findChild<QPushButton *>(QStringLiteral("okButton"))->click();
        QCOMPARE(ShownRows(), 2);

        mFilters->EditFilter(id);
        Editor()->findChild<QComboBox *>(QStringLiteral("filterEffectCombo"))->setCurrentIndex(0);
        Editor()->findChild<QPushButton *>(QStringLiteral("okButton"))->click();
        QCOMPARE(ShownRows(), 1);
    }

    /** The editor of a filter that was removed starts empty, but it must not create the opposite filter. */
    void TestEditingAHideFilterThatDoesNotFitStartsWithHide()
    {
        mTab->session.Filters().Set("a", {.condition = Condition("n", Contains("1")), .hidesMatches = true});
        mFilters->EditFilter(QStringLiteral("a"));
        QVERIFY(mTab->session.Filters().ById().empty());
        QVERIFY(Editor() != nullptr);
        QCOMPARE(
            Editor()->findChild<QComboBox *>(QStringLiteral("filterEffectCombo"))->currentText(), QStringLiteral("Hide")
        );
    }

    void TestAddedFilterCanHideItsMatches()
    {
        mFilters->AddFilter(Column("msg"));
        FilterEditor *const editor = Editor();
        QVERIFY(editor != nullptr);
        auto *const effect = editor->findChild<QComboBox *>(QStringLiteral("filterEffectCombo"));
        QCOMPARE(effect->currentText(), QStringLiteral("Show Only"));
        effect->setCurrentIndex(1);
        editor->findChild<QLineEdit *>(QStringLiteral("filterText"))->setText(QStringLiteral("one"));
        editor->findChild<QPushButton *>(QStringLiteral("okButton"))->click();
        QCOMPARE(ShownRows(), 2);
    }

    void TestTimeRangeReplacesTheOneBefore()
    {
        const int time = Column("time");
        const auto micros = [&](int row) {
            return *loglib::AsEpochMicroseconds(
                mTab->Model()->Table().ValueAt(static_cast<std::size_t>(row), static_cast<std::size_t>(time))
            );
        };
        mFilters->ShowTimeRange(time, micros(0), micros(0));
        QCOMPARE(ShownRows(), 1);
        // The user can drag in both directions.
        mFilters->ShowTimeRange(time, micros(2), micros(1));
        QCOMPARE(ShownRows(), 2);
        QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{1});
    }

    void TestEditorShowsAndReplacesTheFilter()
    {
        SetFilter(&mTab->session, QStringLiteral("a"), Column("n"), loglib::NumberCondition{.min = 2, .max = 3});
        mFilters->EditFilter(QStringLiteral("a"));
        FilterEditor *const editor = Editor();
        QVERIFY(editor != nullptr);
        QCOMPARE(editor->GetNumericRangeMin(), std::optional(2.0));
        QCOMPARE(editor->GetNumericRangeMax(), std::optional(3.0));
        editor->Load(FilterOn(*mTab->Model(), Column("msg"), Contains("one")));
        editor->findChild<QPushButton *>(QStringLiteral("okButton"))->click();
        QCOMPARE(mTab->session.Filters().ById().size(), std::size_t{1});
        QCOMPARE(ShownRows(), 1);
    }

    /** The type of a column can change after its filter was set, and a saved filter can lack its values. */
    void TestFilterThatDoesNotFitIsRemovedInsteadOfEdited()
    {
        const std::vector<std::pair<const char *, FilterTest>> misfits{
            {"n", Contains("1")},
            {"flag", Contains("true")},
            {"msg", loglib::NumberCondition{.min = 1}},
            {"n", loglib::NumberCondition{}},
            {"time", loglib::TimeCondition{}},
            {"flag", loglib::BooleanCondition{.includeTrue = false, .includeFalse = false}},
            {"msg", Values({})},
        };
        for (const auto &[key, test] : misfits)
        {
            const QSignalSpy messages(mFilters, &FilterController::statusMessage);
            SetFilter(&mTab->session, QStringLiteral("a"), Column(key), test);
            mFilters->EditFilter(QStringLiteral("a"));
            QVERIFY2(mTab->session.Filters().ById().empty(), key);
            QCOMPARE(messages.count(), 1);
            QVERIFY(messages.at(0).at(0).toString().contains(QStringLiteral("was removed")));
            QVERIFY(Editor() != nullptr);
            QCOMPARE(Editor()->GetRowToFilter(), Column(key));
        }
    }

    /** Before the first row the column of a filter can be missing or without a type, so the filter cannot be judged. */
    void TestFilterStaysWhenThereAreNoRows()
    {
        loglib::Column column;
        column.header = "time";
        column.keys = {"time"};
        TestTab empty;
        empty.Model()->Table().SetLayout(loglib::ColumnLayout({column}));
        mFilters->Bind(&empty.session);
        SetFilter(&empty.session, QStringLiteral("a"), 0, loglib::TimeCondition{.begin = 1});
        empty.session.Filters().Set("b", {.condition = {.columnKeys = {"missing"}, .test = Contains("x")}});
        const QSignalSpy messages(mFilters, &FilterController::statusMessage);
        mFilters->EditFilter(QStringLiteral("a"));
        mFilters->EditFilter(QStringLiteral("b"));
        QCOMPARE(empty.session.Filters().ById().size(), std::size_t{2});
        QVERIFY(Editor() == nullptr);
        QCOMPARE(messages.count(), 2);
        QVERIFY(messages.at(0).at(0).toString().contains(QStringLiteral("Open a log file")));
        mFilters->Bind(nullptr);
    }

    void TestFilterEditorRefusesAnInvalidPattern()
    {
        mFilters->AddFilter(Column("msg"));
        const QPointer<FilterEditor> editor = Editor();
        QVERIFY(!editor.isNull());
        editor->Load(FilterOn(
            *mTab->Model(),
            Column("msg"),
            loglib::TextCondition{.match = loglib::TextMatch::RegularExpression, .pattern = "*[invalid"}
        ));
        auto *const ok = editor->findChild<QPushButton *>(QStringLiteral("okButton"));
        const auto *const problem = editor->findChild<QLabel *>(QStringLiteral("filterProblem"));
        QVERIFY(problem->isVisible());
        QVERIFY(problem->text().contains(QStringLiteral("Invalid regular expression")));
        QVERIFY(!ok->isEnabled());
        auto *const field = editor->findChild<QLineEdit *>(QStringLiteral("filterText"));
        QVERIFY(field != nullptr);
        QVERIFY(!field->styleSheet().isEmpty());
        QTest::keyClick(field, Qt::Key_Return);
        QVERIFY(editor->isVisible());
        QVERIFY(mTab->session.Filters().ById().empty());

        field->setText(QStringLiteral("^t"));
        QVERIFY(field->styleSheet().isEmpty());
        QVERIFY(!problem->isVisible());
        ok->click();
        QCOMPARE(ShownRows(), 2);
    }

    void TestNewTextFilterStartsWithContains()
    {
        mFilters->AddFilter(Column("msg"));
        const QPointer<FilterEditor> editor = Editor();
        QVERIFY(!editor.isNull());
        QCOMPARE(editor->GetMatchType(), static_cast<int>(loglib::TextMatch::Contains));
        for (const loglib::TextMatch match : {
                 loglib::TextMatch::Exactly,
                 loglib::TextMatch::Wildcard,
                 loglib::TextMatch::RegularExpression,
                 loglib::TextMatch::Contains,
             })
        {
            const loglib::TextCondition condition{.match = match, .pattern = "t"};
            editor->Load(FilterOn(*mTab->Model(), Column("msg"), condition));
            QCOMPARE(editor->GetMatchType(), static_cast<int>(match));
        }
        editor->reject();
    }

    void TestFilterEditorGrowsWithTheFont()
    {
        mFilters->AddFilter(Column("msg"));
        const QPointer<FilterEditor> editor = Editor();
        QVERIFY(!editor.isNull());
        const int before = editor->height();
        QFont font = editor->font();
        font.setPointSizeF(font.pointSizeF() * 2);
        editor->setFont(font);
        QCoreApplication::processEvents();
        QVERIFY(editor->height() > before);
        QVERIFY(editor->height() >= editor->minimumSizeHint().height());
        editor->reject();
    }

    void TestEditorFiltersByTickedLevels()
    {
        TestTab levels;
        QVERIFY(levels.Open("{\"level\":\"info\"}\n{\"level\":\"error\"}\n{\"level\":\"INFO\"}\n"));
        mFilters->Bind(&levels.session);
        const int column = FindColumnByKeys(*levels.session.Model(), {"level"});
        mFilters->AddFilter(column);
        const QPointer<FilterEditor> editor = Editor();
        QVERIFY(!editor.isNull());
        auto *const ok = editor->findChild<QPushButton *>(QStringLiteral("okButton"));
        // Without a value the filter would hide every row.
        ok->click();
        QVERIFY(editor->isVisible());
        QVERIFY(levels.session.Filters().ById().empty());

        editor->Load(FilterOn(*levels.Model(), column, Values({QStringLiteral("Info")})));
        ok->click();
        QCOMPARE(levels.session.Filters().ById().size(), std::size_t{1});
        QCOMPARE(levels.session.FilterProxy()->rowCount(), 2);
        mFilters->Bind(nullptr);
    }

    void TestAdvancedEditorReplacesTheExpression()
    {
        const auto answer = [this](const QString &query, bool accept) {
            QTimer::singleShot(0, this, [this, query, accept] {
                auto *const editor = mWindow->findChild<AdvancedFilterEditor *>();
                QVERIFY(editor != nullptr);
                editor->SetQueryText(query);
                editor->done(accept ? QDialog::Accepted : QDialog::Rejected);
            });
            mFilters->OpenAdvancedEditor();
        };
        answer(QStringLiteral("n >= 2"), /*accept=*/false);
        QCOMPARE(ShownRows(), 3);
        answer(QStringLiteral("n >= 2"), /*accept=*/true);
        QCOMPARE(ShownRows(), 2);
        QVERIFY(mClearAll->isEnabled());
        answer(QString(), /*accept=*/true);
        QCOMPARE(ShownRows(), 3);
        mFilters->Bind(nullptr);
        mFilters->OpenAdvancedEditor();
    }

    void TestAdvancedFilterNamesAnUnknownColumn()
    {
        QTimer::singleShot(0, this, [this] {
            auto *const editor = mWindow->findChild<AdvancedFilterEditor *>();
            QVERIFY(editor != nullptr);
            const auto *const status = editor->findChild<QLabel *>(QStringLiteral("advancedFilterStatusLabel"));
            const auto *const ok = editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
            editor->SetQueryText(QStringLiteral("msg:t"));
            QCOMPARE(status->text(), QStringLiteral("Valid query."));

            editor->SetQueryText(QStringLiteral("mesg:t"));
            QVERIFY(status->text().contains(QStringLiteral("No column \"mesg\". Did you mean \"msg\"?")));
            QVERIFY(ok->isEnabled());

            editor->SetQueryText(QStringLiteral("elsewhere:t"));
            QVERIFY(status->text().contains(QStringLiteral("No column \"elsewhere\".")));
            QVERIFY(!status->text().contains(QStringLiteral("Did you mean")));
            QVERIFY(ok->isEnabled());
            editor->accept();
        });
        mFilters->OpenAdvancedEditor();
        // The dialog says that the condition has no effect.
        QCOMPARE(ShownRows(), 3);
        QVERIFY(mClearAll->isEnabled());
        mFilters->Bind(nullptr);
    }

    void TestNoEditorWithoutRows()
    {
        TestTab empty;
        mFilters->Bind(&empty.session);
        const QSignalSpy messages(mFilters, &FilterController::statusMessage);
        mFilters->AddFilter();
        QCOMPARE(messages.count(), 1);
        QVERIFY(Editor() == nullptr);
        mFilters->Bind(nullptr);
    }
};

QTEST_MAIN(FilterControllerTest)
#include "filter_controller_test.moc"
