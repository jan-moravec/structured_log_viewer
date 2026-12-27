/** Tests for the menus and dialogs that change the filters of the selected tab. */

#include "dialogs/advanced_filter_editor.hpp"
#include "dialogs/filter_editor.hpp"
#include "filter_conditions.hpp"
#include "models/log_filter_model.hpp"
#include "test_tab.hpp"
#include "window/filter_controller.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/core/log_value.hpp>

#include <QAction>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QWidget>

#include <optional>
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
        return mTab->session.FindColumnIndexByKeys({key});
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
        mTab.emplace();
        QVERIFY(mTab->Open(LINES));
        mWindow.emplace();
        mFiltersMenu.emplace();
        mClearAll = mFiltersMenu->addAction(QStringLiteral("Clear"));
        mFilters = new FilterController(&*mFiltersMenu, mClearAll, nullptr, &*mWindow);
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
        QVERIFY(Entry(menu, QStringLiteral("Add filter on \"flag\"")) == nullptr);

        // The column moves while the menu is open.
        QAction *const add = Entry(menu, QStringLiteral("Add filter on \"msg\""));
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
        QCOMPARE(mTab->session.SimpleLeaves().size(), std::size_t{2});
    }

    void TestTimeEntriesHideTheRowsOnOneSide()
    {
        QMenu menu;
        mFilters->AppendTimeEntries(&menu, 1);
        QCOMPARE(Texts(menu).size(), 2);
        Entry(menu, QStringLiteral("Show only newer logs"))->trigger();
        QCOMPARE(ShownRows(), 2);
        Entry(menu, QStringLiteral("Show only older logs"))->trigger();
        QCOMPARE(ShownRows(), 1);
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
        QCOMPARE(mTab->session.SimpleLeaves().size(), std::size_t{1});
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
        QCOMPARE(mTab->session.SimpleLeaves().size(), std::size_t{1});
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
            QVERIFY2(mTab->session.SimpleLeaves().empty(), key);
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
        empty.session.SetFilter("b", {.columnKeys = {"missing"}, .test = Contains("x")});
        const QSignalSpy messages(mFilters, &FilterController::statusMessage);
        mFilters->EditFilter(QStringLiteral("a"));
        mFilters->EditFilter(QStringLiteral("b"));
        QCOMPARE(empty.session.SimpleLeaves().size(), std::size_t{2});
        QVERIFY(Editor() == nullptr);
        QCOMPARE(messages.count(), 2);
        QVERIFY(messages.at(0).at(0).toString().contains(QStringLiteral("Open a log file")));
        mFilters->Bind(nullptr);
    }

    void TestEditorRefusesAPatternThatDoesNotCompile()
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
        ok->click();
        QVERIFY(editor->isVisible());
        QVERIFY(mTab->session.SimpleLeaves().empty());
        auto *const field = qobject_cast<QLineEdit *>(editor->focusWidget());
        QVERIFY(field != nullptr);
        QVERIFY(!field->styleSheet().isEmpty());
        QVERIFY(field->toolTip().contains(QStringLiteral("Invalid regular expression")));

        field->setText(QStringLiteral("^t"));
        QVERIFY(field->styleSheet().isEmpty());
        QVERIFY(field->toolTip().isEmpty());
        ok->click();
        QCOMPARE(ShownRows(), 2);
    }

    void TestEditorFiltersByTickedLevels()
    {
        TestTab levels;
        QVERIFY(levels.Open("{\"level\":\"info\"}\n{\"level\":\"error\"}\n{\"level\":\"INFO\"}\n"));
        mFilters->Bind(&levels.session);
        const int column = levels.session.FindColumnIndexByKeys({"level"});
        mFilters->AddFilter(column);
        const QPointer<FilterEditor> editor = Editor();
        QVERIFY(!editor.isNull());
        auto *const ok = editor->findChild<QPushButton *>(QStringLiteral("okButton"));
        // Without a value the filter would hide every row.
        ok->click();
        QVERIFY(editor->isVisible());
        QVERIFY(levels.session.SimpleLeaves().empty());

        editor->Load(FilterOn(*levels.Model(), column, Values({QStringLiteral("Info")})));
        ok->click();
        QCOMPARE(levels.session.SimpleLeaves().size(), std::size_t{1});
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
