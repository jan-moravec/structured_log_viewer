/** Tests for the menus and dialogs that sort, hide and edit the columns of the selected tab. */

#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "models/log_filter_model.hpp"
#include "test_tab.hpp"
#include "window/column_menus.hpp"
#include "window/filter_controller.hpp"

#include <QAction>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLineEdit>
#include <QMenu>
#include <QPoint>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QWidget>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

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

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class ColumnMenusTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] int Column(const char *key) const
    {
        return mTab->session.FindColumnIndexByKeys({key});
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
        mTab.emplace();
        QVERIFY(mTab->Open(LINES));
        mSortMenu.emplace();
        mFiltersMenu.emplace();
        mWindow.emplace();
        mClearSort = new QAction(QStringLiteral("Clear"), &*mWindow);
        auto *const filters = new FilterController(&*mFiltersMenu, new QAction(&*mWindow), nullptr, &*mWindow);
        filters->Bind(&mTab->session);
        mMenus = new ColumnMenus(&*mSortMenu, mClearSort, filters, nullptr, &*mWindow);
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
        emit mSortMenu->aboutToShow();
        QCOMPARE(mSortMenu->actions().front(), mClearSort);
        QCOMPARE(Texts(*mSortMenu).size(), 5);

        Entry(*mSortMenu, QStringLiteral("▼ \"n\""))->trigger();
        const LogFilterModel *const rows = mTab->session.FilterProxy();
        QCOMPARE(rows->SortColumn(), Column("n"));
        QCOMPARE(rows->SortOrder(), Qt::DescendingOrder);
        QVERIFY(mClearSort->isEnabled());
        emit mSortMenu->aboutToShow();
        QVERIFY(Entry(*mSortMenu, QStringLiteral("▼ \"n\""))->isChecked());
        QVERIFY(!Entry(*mSortMenu, QStringLiteral("▲ \"n\""))->isChecked());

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

    void TestSortMenuSaysWhyItIsEmpty()
    {
        QMenu menu;
        mTab->view.SetColumnVisible(0, false);
        mTab->view.SetColumnVisible(1, false);
        mMenus->FillSortMenu(&menu);
        QCOMPARE(menu.actions().size(), 1);
        QVERIFY(!menu.actions().front()->isEnabled());
        QVERIFY(menu.actions().front()->text().contains(QStringLiteral("every column is hidden")));
    }

    void TestTogglesFollowAColumnThatMoved()
    {
        QMenu menu;
        mMenus->AppendColumnToggles(&menu);
        QCOMPARE(menu.actions().size(), 2);
        const int before = Column("msg");
        mTab->Model()->MoveColumn(before, 1 - before);
        Entry(menu, QStringLiteral("msg"))->trigger();
        QVERIFY(mTab->Table()->horizontalHeader()->isSectionHidden(Column("msg")));
        QVERIFY(!mTab->Table()->horizontalHeader()->isSectionHidden(Column("n")));
        Entry(menu, QStringLiteral("msg"))->trigger();
        QVERIFY(!mTab->Table()->horizontalHeader()->isSectionHidden(Column("msg")));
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
