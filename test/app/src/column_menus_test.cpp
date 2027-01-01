/** Tests for the menus and dialogs that sort, hide and edit the columns of the selected tab. */

#include "commands/column_menus.hpp"
#include "commands/filter_controller.hpp"
#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/session_loader.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "views/column_view.hpp"
#include "window/status_panel.hpp"

#include <loglib/config/column.hpp>
#include <loglib/table/log_table.hpp>

#include <QAction>
#include <QByteArray>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLineEdit>
#include <QMenu>
#include <QPoint>
#include <QPushButton>
#include <QSignalSpy>
#include <QStatusBar>
#include <QStringList>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTest>
#include <QTimer>
#include <QWidget>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr auto LINES = R"({"n":2,"msg":"b"}
{"n":1,"msg":"a"}
{"n":3,"msg":"c"}
)";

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

QAction *Entry(const QMenu &menu, const QString &text)
{
    const qsizetype index = Texts(menu).indexOf(text);
    QList<QAction *> actions = menu.actions();
    actions.removeIf([](const QAction *action) { return action->isSeparator(); });
    return actions.value(index);
}

/** Rows with few different values. Two of the values are too long for an enumeration, one for each column. */
QByteArray LinesWithTwoLongValues()
{
    constexpr int ROWS = 400;
    constexpr int LONG_ROW = 200;
    const QString longValue(70, QLatin1Char('x'));
    QByteArray lines;
    for (int row = 0; row < ROWS; ++row)
    {
        const QString level = row == LONG_ROW ? longValue : QStringLiteral("info");
        const QString text = row == LONG_ROW + 1 ? longValue : QStringLiteral("text %1").arg(row % 3);
        lines += QStringLiteral("{\"level\":\"%1\",\"note\":\"%2\"}\n").arg(level, text).toUtf8();
    }
    return lines;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ColumnMenusTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] int Column(const char *key) const
    {
        return FindColumnByKeys(*mTab->session.Model(), {key});
    }

    [[nodiscard]] loglib::ColumnType TypeOf(const char *key) const
    {
        return mTab->Model()->Layout().Columns().at(static_cast<std::size_t>(Column(key))).type;
    }

    /** Checks that the header, the sort entries and the status bar warn about these columns and no others. */
    void CheckWarnings(const QStringList &expected)
    {
        mTab->Model()->RefreshColumnHealth();
        QStringList withIcon;
        QStringList withoutSorting;
        for (const char *const key : {"level", "note"})
        {
            const int column = Column(key);
            const QString name = QString::fromLatin1(key);
            const QString toolTip = mTab->Model()->headerData(column, Qt::Horizontal, Qt::ToolTipRole).toString();
            const bool hasIcon = mTab->Model()->headerData(column, Qt::Horizontal, Qt::DecorationRole).isValid();
            QCOMPARE(toolTip.contains(QStringLiteral("do not match")), hasIcon);
            if (hasIcon)
            {
                withIcon << name;
            }
            const std::unique_ptr<QMenu> menu(mMenus->CreateHeaderMenu(column));
            if (!Entry(*menu, QStringLiteral("Sort Ascending by \"%1\"").arg(name))->isEnabled())
            {
                withoutSorting << name;
            }
        }
        QCOMPARE(withIcon, expected);
        QCOMPARE(withoutSorting, expected);

        QStatusBar bar;
        StatusPanel panel(&bar);
        panel.Bind(&mTab->session);
        QCOMPARE(bar.findChild<QPushButton *>(QStringLiteral("diagnosticsButton"))->isHidden(), expected.isEmpty());
        panel.Bind(nullptr);
    }

    std::optional<TestTab> mTab;
    std::optional<QMenu> mSortMenu;
    std::optional<QMenu> mFiltersMenu;
    std::optional<QWidget> mWindow;
    QAction *mClearSort = nullptr;
    ColumnMenus *mMenus = nullptr;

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
        mSortMenu.emplace();
        mFiltersMenu.emplace();
        mWindow.emplace();
        mClearSort = new QAction(QStringLiteral("Clear"), &*mWindow);
        auto *const filters = new FilterController(&*mFiltersMenu, new QAction(&*mWindow), Services().theme, &*mWindow);
        filters->Bind(&mTab->session);
        mMenus = new ColumnMenus(&*mSortMenu, mClearSort, filters, Services().theme, &*mWindow);
        mMenus->Bind(&mTab->session, &mTab->view);
    }

    void cleanup()
    {
        mWindow.reset();
        mFiltersMenu.reset();
        mSortMenu.reset();
        mTab.reset();
    }

    void TestSortMenuSortsAndClears()
    {
        QVERIFY(!mClearSort->isEnabled());
        const auto entry = [this](const char *menu) {
            emit mSortMenu->aboutToShow();
            return Entry(*mSortMenu->findChild<QMenu *>(QString::fromLatin1(menu)), QStringLiteral("n"));
        };
        emit mSortMenu->aboutToShow();
        QCOMPARE(mSortMenu->actions().size(), 4);
        QCOMPARE(mSortMenu->actions().last(), mClearSort);

        entry("sortDescendingMenu")->trigger();
        const LogFilterModel *const rows = mTab->session.FilterProxy();
        QCOMPARE(rows->SortColumn(), Column("n"));
        QCOMPARE(rows->SortOrder(), Qt::DescendingOrder);
        QVERIFY(mClearSort->isEnabled());
        QVERIFY(entry("sortDescendingMenu")->isChecked());
        QVERIFY(!entry("sortAscendingMenu")->isChecked());

        // Another tab has its own sorting.
        TestTab other;
        QVERIFY(other.Open(LINES));
        mMenus->Bind(&other.session, &other.view);
        QVERIFY(!mClearSort->isEnabled());
        mMenus->Bind(&mTab->session, &mTab->view);
        QVERIFY(mClearSort->isEnabled());

        mClearSort->trigger();
        QCOMPARE(rows->SortColumn(), -1);
        QVERIFY(!mClearSort->isEnabled());
    }

    void TestDetectedTypeNeverWarns()
    {
        // While the log grows, both columns are of a type that their long value does not fit.
        QVERIFY(mTab->Follow(LinesWithTwoLongValues()));
        QTRY_COMPARE_WITH_TIMEOUT(mTab->Model()->rowCount(), 400, TestTab::TIMEOUT_MS);
        mMenus->Bind(&mTab->session, &mTab->view);
        QCOMPARE(TypeOf("level"), loglib::ColumnType::Level);
        QCOMPARE(TypeOf("note"), loglib::ColumnType::Enumeration);
        CheckWarnings({});

        // The counts are still there for who wants to know them.
        const ConfigurationDiagnosticsDialog dialog(mTab->Model());
        const auto *const table = dialog.findChild<QTableWidget *>(QStringLiteral("diagnosticsTable"));
        const QList<QTableWidgetItem *> found = table->findItems(QStringLiteral("level"), Qt::MatchExactly);
        QVERIFY(!found.isEmpty());
        QCOMPARE(table->item(found.front()->row(), 6)->text(), QStringLiteral("1"));
        QVERIFY(found.front()->icon().isNull());
        QCOMPARE(found.front()->background().style(), Qt::NoBrush);
    }

    void TestChosenTypeStillWarns()
    {
        QVERIFY(mTab->Append(QStringLiteral("long.jsonl"), LinesWithTwoLongValues()));
        mTab->session.Loader()->ReplaceWithFiles({mTab->PathOf(QStringLiteral("long.jsonl"))});
        QTRY_VERIFY_WITH_TIMEOUT(
            mTab->Model()->rowCount() == 400 && !mTab->session.Source().IsActive(), TestTab::TIMEOUT_MS
        );
        CheckWarnings({});
        QCOMPARE(TypeOf("note"), loglib::ColumnType::String);
        mTab->Model()->Table().SetColumnType(
            static_cast<std::size_t>(Column("note")), loglib::ColumnType::Enumeration, false
        );
        CheckWarnings({QStringLiteral("note")});
    }

    void TestSortMenuSaysWhyItIsEmpty()
    {
        QMenu menu;
        mTab->view.Columns().SetVisible(0, false);
        mTab->view.Columns().SetVisible(1, false);
        mMenus->FillSortMenu(&menu);
        QCOMPARE(menu.actions().size(), 1);
        QVERIFY(!menu.actions().front()->isEnabled());
        QVERIFY(menu.actions().front()->text().contains(QStringLiteral("every column is hidden")));
    }

    void TestHeaderMenuFollowsAColumnThatMoved()
    {
        const int before = Column("msg");
        const std::unique_ptr<QMenu> menu(mMenus->CreateHeaderMenu(before));
        mTab->Model()->MoveColumn(before, 1 - before);
        Entry(*menu, QStringLiteral("Hide \"msg\""))->trigger();
        QVERIFY(mTab->Table()->horizontalHeader()->isSectionHidden(Column("msg")));
        QVERIFY(!mTab->Table()->horizontalHeader()->isSectionHidden(Column("n")));
    }

    void TestHeaderMenuActsOnItsColumn()
    {
        const std::unique_ptr<QMenu> menu(mMenus->CreateHeaderMenu(Column("n")));
        QVERIFY(menu != nullptr);
        Entry(*menu, QStringLiteral("Sort Ascending by \"n\""))->trigger();
        QCOMPARE(mTab->session.FilterProxy()->SortColumn(), Column("n"));
        // Hiding the column also ends the sorting, which nothing would show any more.
        Entry(*menu, QStringLiteral("Hide \"n\""))->trigger();
        QCOMPARE(mTab->session.FilterProxy()->SortColumn(), -1);

        QVERIFY(mMenus->CreateHeaderMenu(-1) == nullptr);
        QVERIFY(mMenus->CreateHeaderMenu(2) == nullptr);
    }

    void TestARightClickOnAHeaderShowsItsMenu()
    {
        QHeaderView *const header = mTab->Table()->horizontalHeader();
        emit header->customContextMenuRequested(
            QPoint(header->sectionViewportPosition(Column("msg")) + 1, header->height() / 2)
        );
        const auto *const menu = mTab->Table()->findChild<QMenu *>();
        QVERIFY(menu != nullptr);
        QVERIFY(Entry(*menu, QStringLiteral("Hide \"msg\"")) != nullptr);

        QTimer::singleShot(0, this, [this] {
            auto *const editor = mWindow->findChild<ColumnEditor *>();
            QVERIFY(editor != nullptr);
            editor->findChild<QLineEdit *>()->setText(QStringLiteral("Message"));
            editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        });
        Entry(*menu, QStringLiteral("Edit Column \"msg\"…"))->trigger();
        QCOMPARE(
            mTab->Model()->Layout().Columns().at(static_cast<std::size_t>(Column("msg"))).header, std::string("Message")
        );
    }

    void TestEditorChangesTheColumnAndReportsIt()
    {
        const QSignalSpy edited(mMenus, &ColumnMenus::columnEdited);
        QTimer::singleShot(0, this, [this] {
            auto *const editor = mWindow->findChild<ColumnEditor *>();
            editor->reject();
        });
        mMenus->EditColumn(Column("n"));
        QCOMPARE(edited.count(), 0);
        QTimer::singleShot(0, this, [this] {
            auto *const editor = mWindow->findChild<ColumnEditor *>();
            editor->accept();
        });
        mMenus->EditColumn(Column("n"));
        QCOMPARE(edited.count(), 1);
    }

    void TestManagerClosesWithTheTab()
    {
        mMenus->ShowManager();
        const QPointer<ColumnsManagerDialog> manager = mWindow->findChild<ColumnsManagerDialog *>();
        QVERIFY(!manager.isNull());
        emit manager->columnVisibilityChangeRequested(0, false);
        QVERIFY(mTab->Table()->horizontalHeader()->isSectionHidden(0));

        TestTab other;
        QVERIFY(other.Open(LINES));
        mMenus->Bind(&other.session, &other.view);
        emit manager->columnVisibilityChangeRequested(1, false);
        QVERIFY(!mTab->Table()->horizontalHeader()->isSectionHidden(1));
        QVERIFY(!other.Table()->horizontalHeader()->isSectionHidden(1));
        QTRY_VERIFY(manager.isNull());
        mMenus->Bind(nullptr, nullptr);
    }
};

QTEST_MAIN(ColumnMenusTest)
#include "column_menus_test.moc"
