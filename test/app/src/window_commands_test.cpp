/** Tests for the commands of a main window: where they are, how they are named, and which keys they have. */

#include "dialogs/about_dialog.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/export_dialog.hpp"
#include "dialogs/preferences_editor.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_detail_dock.hpp"
#include "filter_conditions.hpp"
#include "models/anchor_manager.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session_edits.hpp"
#include "settings/app_settings.hpp"
#include "support/qstring_path.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "theme/anchor_colors.hpp"
#include "theme/dark_outline_style.hpp"
#include "theme/theme_control.hpp"
#include "views/column_view.hpp"
#include "views/goto_navigator.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/overview_rail_widget.hpp"
#include "window/disabled_reason.hpp"
#include "window/row_actions.hpp"
#include "window/session_tabs.hpp"
#include "window/tab_menus.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/table/log_table.hpp>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QChar>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QHeaderView>
#include <QImage>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPalette>
#include <QPoint>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStringList>
#include <QStyle>
#include <QStyleOption>
#include <QTabBar>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolBar>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>
#include <QWidget>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace apptest_support;

namespace
{

constexpr int TIMEOUT_MS = 60000;

constexpr auto LINES = R"({"level":"info","msg":"one","n":1}
{"level":"error","msg":"two","n":2}
{"level":"info","msg":"three","n":3}
)";

/** Takes the place of the browser. */
class UrlRecorder : public QObject
{
    Q_OBJECT

public:
    QList<QUrl> opened;

public slots:
    void Open(const QUrl &url)
    {
        opened.append(url);
    }
};

/** Returns the entries of the menus in a menu bar or menu, with those of all submenus. */
QList<QAction *> EntriesOf(const QWidget *menu)
{
    QList<QAction *> entries;
    for (QAction *const entry : menu->actions())
    {
        entries.append(entry);
        if (entry->menu() != nullptr)
        {
            entries.append(EntriesOf(entry->menu()));
        }
    }
    return entries;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class WindowCommandsTest : public QObject
{
    Q_OBJECT

private:
    /** Writes lines of JSON to a file, opens it in the selected tab and waits for the rows. */
    [[nodiscard]] bool Open(const QByteArray &lines, const QString &name = QStringLiteral("a.jsonl")) const
    {
        QFile file(mDir->filePath(name));
        if (!file.open(QIODevice::WriteOnly) || file.write(lines) != lines.size())
        {
            return false;
        }
        file.close();
        LogSession *const session = mWindow->activeSession();
        session->Loader()->OpenFiles({file.fileName()});
        return QTest::qWaitFor(
            [session] { return session->Model()->rowCount() > 0 && !session->Source().IsActive(); }, TIMEOUT_MS
        );
    }

    /** Writes lines of JSON to a file, follows it in the selected tab and waits for the rows. */
    [[nodiscard]] bool Follow(const QByteArray &lines) const
    {
        QFile file(mDir->filePath(QStringLiteral("tail.jsonl")));
        if (!file.open(QIODevice::WriteOnly) || file.write(lines) != lines.size())
        {
            return false;
        }
        file.close();
        LogSession *const session = mWindow->activeSession();
        session->Loader()->OpenLiveTail(file.fileName());
        const qsizetype rows = lines.count('\n');
        return QTest::qWaitFor([session, rows] { return session->Model()->rowCount() == rows; }, TIMEOUT_MS);
    }

    [[nodiscard]] LogTableView *Table() const
    {
        return mWindow->activeSessionView()->TableView();
    }

    [[nodiscard]] QPushButton *Button(const char *name) const
    {
        return mWindow->findChild<QPushButton *>(QString::fromLatin1(name));
    }

    std::optional<QTemporaryDir> mDir;
    std::optional<ThemeControl> mTheme;
    std::optional<TestWindow> mWindow;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        TestPrompts().Clear();
        mDir.emplace();
        mTheme.emplace(TestSettings(), TestFolders().themes, QApplication::font());
        mWindow.emplace(&*mTheme);
    }

    void cleanup()
    {
        mWindow.reset();
        mTheme.reset();
        mDir.reset();
    }

    void TestEveryCommandWithAShortcutIsInAMenu()
    {
        QVERIFY(Open(LINES));
        const QList<QAction *> inMenus = EntriesOf(mWindow->menuBar());
        for (const QAction *const action : mWindow->findChildren<QAction *>())
        {
            // Text fields have actions of their own, for example to clear them.
            if (qobject_cast<QLineEdit *>(action->parent()) != nullptr)
            {
                continue;
            }
            QVERIFY2(action->shortcuts().isEmpty() || inMenus.contains(action), qPrintable(action->text()));
        }
    }

    void TestNoShortcutIsUsedTwice()
    {
        QVERIFY(Open(LINES));
        QHash<QKeySequence, QString> users;
        for (const QAction *const action : mWindow->findChildren<QAction *>())
        {
            for (const QKeySequence &keys : action->shortcuts())
            {
                QVERIFY2(!users.contains(keys), qPrintable(action->text() + users.value(keys)));
                users.insert(keys, action->text());
            }
        }
        QVERIFY(users.contains(QKeySequence(QStringLiteral("Ctrl+Q"))));
        QVERIFY(!users.contains(QKeySequence(Qt::Key_F5)));
    }

    void TestCommandsUseTitleCaseAndTheEllipsis()
    {
        QVERIFY(Open(LINES));
        const QStringList lowerCase{"of", "to", "by", "in", "on", "or", "the", "a", "from", "as"};
        for (const QAction *const entry : EntriesOf(mWindow->menuBar()))
        {
            const QString text = entry->text().remove(QLatin1Char('&'));
            QVERIFY2(!text.contains(QStringLiteral("...")), qPrintable(text));
            if (entry->parent() != nullptr && entry->parent()->objectName() == QStringLiteral("menuSort"))
            {
                // The names of the columns are as they are in the log.
                continue;
            }
            for (const QString &word : text.split(QLatin1Char(' '), Qt::SkipEmptyParts))
            {
                QVERIFY2(!word.front().isLower() || lowerCase.contains(word), qPrintable(text));
            }
        }
    }

    /** With two equal keys, the key only moves between the entries instead of choosing one. */
    void TestNoMenuHasTwoEqualAccessKeys()
    {
        QVERIFY(Open(LINES));
        const auto check = [](const QWidget *menu, const QString &name) {
            QHash<QChar, QString> users;
            for (const QAction *const entry : menu->actions())
            {
                const QKeySequence keys = QKeySequence::mnemonic(entry->text());
                if (keys.isEmpty())
                {
                    continue;
                }
                const QChar key = keys.toString(QKeySequence::PortableText).back();
                QVERIFY2(!users.contains(key), qPrintable(name + u": " + users.value(key) + u", " + entry->text()));
                users.insert(key, entry->text());
            }
        };
        check(mWindow->menuBar(), QStringLiteral("menu bar"));
        for (const QAction *const title : mWindow->menuBar()->actions())
        {
            emit title->menu()->aboutToShow();
            check(title->menu(), title->text());
            emit title->menu()->aboutToHide();
        }
        const std::unique_ptr<QMenu> tab(mWindow->findChild<TabMenus *>()->CreateTabMenu(0));
        check(tab.get(), QStringLiteral("tab"));
    }

    void TestZoomChangesEveryTabAndIsRemembered()
    {
        QVERIFY(Open(LINES));
        LogTableView *const first = Table();
        const int rowHeight = first->verticalHeader()->defaultSectionSize();
        const int columnWidth = first->columnWidth(0);
        const qreal logFontSize = mTheme->LogFont().pointSizeF();
        mWindow->Trigger("actionNewTab");
        QVERIFY(Open(LINES, QStringLiteral("other.jsonl")));

        QVERIFY(!mWindow->Action("actionResetZoom")->isEnabled());
        while (mWindow->Action("actionZoomIn")->isEnabled())
        {
            mWindow->Trigger("actionZoomIn");
        }
        QCOMPARE(TestSettings().TableZoom(), 300);
        QCOMPARE(mTheme->TableFont().pointSizeF(), 3 * logFontSize);
        QCOMPARE(mTheme->LogFont().pointSizeF(), logFontSize);
        for (const LogTableView *const table : {first, Table()})
        {
            QVERIFY(table->verticalHeader()->defaultSectionSize() > 2 * rowHeight);
        }
        QVERIFY(first->columnWidth(0) > 2 * columnWidth);

        // A window of the next start begins with the same size.
        mWindow.reset();
        const ThemeControl nextTheme(TestSettings(), TestFolders().themes, QApplication::font());
        QCOMPARE(nextTheme.TableZoom(), 3.0);
        mWindow.emplace(&*mTheme);
        QVERIFY(!mWindow->Action("actionZoomIn")->isEnabled());

        while (mWindow->Action("actionZoomOut")->isEnabled())
        {
            mWindow->Trigger("actionZoomOut");
        }
        QCOMPARE(TestSettings().TableZoom(), 50);
        QVERIFY(Table()->verticalHeader()->defaultSectionSize() < rowHeight);
        mWindow->Trigger("actionResetZoom");
        QCOMPARE(TestSettings().TableZoom(), 100);
        QCOMPARE(Table()->verticalHeader()->defaultSectionSize(), rowHeight);
    }

    void TestCompactRowsChangesEveryTabOfEveryWindow()
    {
        QVERIFY(Open(LINES));
        const LogTableView *const first = Table();
        mWindow->Trigger("actionNewTab");
        QVERIFY(Open(LINES, QStringLiteral("other.jsonl")));
        TestWindow other(&*mTheme);
        const QList<const LogTableView *> tables{first, Table(), other.activeSessionView()->TableView()};
        QVERIFY(mWindow->Action("actionCompactRows")->isChecked());
        const int compact = first->verticalHeader()->defaultSectionSize();

        mWindow->Trigger("actionCompactRows");
        QVERIFY(!TestSettings().CompactRows());
        QVERIFY(!other.Action("actionCompactRows")->isChecked());
        for (const LogTableView *const table : tables)
        {
            QVERIFY(table->verticalHeader()->defaultSectionSize() > compact);
        }

        other.Trigger("actionCompactRows");
        QVERIFY(mWindow->Action("actionCompactRows")->isChecked());
        for (const LogTableView *const table : tables)
        {
            QCOMPARE(table->verticalHeader()->defaultSectionSize(), compact);
        }
    }

    void TestFullScreenReturnsToTheMaximizedWindow()
    {
        mWindow->showMaximized();
        mWindow->Trigger("actionFullScreen");
        QVERIFY(mWindow->isFullScreen());
        QVERIFY(mWindow->Action("actionFullScreen")->isChecked());
        mWindow->Trigger("actionFullScreen");
        QVERIFY(!mWindow->isFullScreen());
        QVERIFY(mWindow->isMaximized());

        // The desktop can leave the full screen mode too.
        mWindow->showNormal();
        mWindow->Trigger("actionFullScreen");
        mWindow->showNormal();
        QVERIFY(!mWindow->Action("actionFullScreen")->isChecked());
    }

    void TestTheViewMenuDoesNotListTheColumns()
    {
        QVERIFY(Open(LINES));
        for (const QAction *const entry : mWindow->findChild<QMenu *>(QStringLiteral("menuView"))->actions())
        {
            QVERIFY(entry->text() != QStringLiteral("msg"));
        }
    }

    void TestManageColumnsBringsHiddenColumnsBack()
    {
        QVERIFY(Open(LINES));
        const int columns = mWindow->activeSession()->Model()->columnCount();
        QCOMPARE(columns, 3);
        for (int column = 0; column < columns; ++column)
        {
            mWindow->activeSessionView()->Columns().SetVisible(column, false);
        }
        QVERIFY(mWindow->Action("actionManageColumns")->isEnabled());
        mWindow->Trigger("actionManageColumns");
        const auto *const manager = mWindow->findChild<ColumnsManagerDialog *>();
        QVERIFY(manager != nullptr && !manager->isHidden());
        constexpr int VISIBLE_COLUMN = 4;
        QTableWidgetItem *const box =
            manager->findChild<QTableWidget *>(QStringLiteral("columnsTable"))->item(1, VISIBLE_COLUMN);
        QCOMPARE(box->checkState(), Qt::Unchecked);
        box->setCheckState(Qt::Checked);
        QVERIFY(!Table()->horizontalHeader()->isSectionHidden(1));
    }

    /** macOS moves entries by their role. It must not guess the role from a text, which can be the name of a column. */
    void TestOnlyFixedEntriesMoveToTheMenuOfTheApplication()
    {
        QCOMPARE(mWindow->Action("actionExit")->menuRole(), QAction::QuitRole);
        QCOMPARE(mWindow->Action("actionPreferences")->menuRole(), QAction::PreferencesRole);
        QCOMPARE(mWindow->Action("actionAbout")->menuRole(), QAction::AboutRole);
        QCOMPARE(mWindow->Action("actionRegexTemplates")->menuRole(), QAction::NoRole);

        QVERIFY(Open("{\"setup\":1}\n"));
        SetFilter(mWindow->activeSession(), QStringLiteral("a"), 0, loglib::TextCondition{.pattern = "setup"});
        for (const QAction *const menuAction : mWindow->menuBar()->actions())
        {
            for (const QAction *const entry : menuAction->menu()->findChildren<QAction *>())
            {
                QVERIFY2(entry->menuRole() != QAction::TextHeuristicRole, qPrintable(entry->text()));
            }
        }
    }

    void TestCopyCellAndSelectAll()
    {
        QVERIFY(Open("{\"msg\":\"one\\ntwo\"}\n{\"msg\":\"three\"}\n"));
        Table()->setCurrentIndex(Table()->model()->index(0, 0));
        mWindow->Trigger("actionCopyCell");
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("one\ntwo"));
        mWindow->Trigger("actionSelectAll");
        QCOMPARE(Table()->selectionModel()->selectedRows().size(), 2);
    }

    /** The button goes away with the notice, and the arrow keys have to work in the rows again. */
    void TestClearingTheFilterFromTheNoticeGivesTheFocusToTheRows()
    {
        QVERIFY(Open(LINES));
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowActive(&*mWindow));
        const int rows = Table()->model()->rowCount();
        mWindow->activeSession()->Filters().Set(
            "a", {.condition = {.columnKeys = {"msg"}, .test = loglib::TextCondition{.pattern = "no such text"}}}
        );
        QCOMPARE(Table()->model()->rowCount(), 0);
        auto *const clear =
            mWindow->activeSessionView()->findChild<QPushButton *>(QStringLiteral("noRowsClearFiltersButton"));
        QVERIFY(clear != nullptr && clear->isVisible());
        clear->setFocus();
        QTest::keyClick(clear, Qt::Key_Space);
        QCOMPARE(Table()->model()->rowCount(), rows);
        QVERIFY(Table()->hasFocus());
    }

    void TestCtrl0ResetsTheZoomAndKeepsTheAnchor()
    {
        QVERIFY(Open(LINES));
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowActive(&*mWindow));
        Table()->setFocus();
        Table()->selectRow(0);
        mWindow->Trigger("actionAnchorColor1");
        mWindow->Trigger("actionZoomIn");
        QVERIFY(TestSettings().TableZoom() > 100);

        QTest::keyClick(Table(), Qt::Key_0, Qt::ControlModifier);
        // Later tests select rows, which Ctrl would change.
        QTest::keyRelease(Table(), Qt::Key_Control, Qt::NoModifier);
        QCOMPARE(TestSettings().TableZoom(), 100);
        QCOMPARE(mWindow->activeSession()->Anchors()->Count(), 1);
    }

    void TestAnchorsMenuFollowsTheSelection()
    {
        QVERIFY(Open(LINES));
        auto *const menu = mWindow->findChild<QMenu *>(QStringLiteral("menuAnchors"));
        const QAction *const colors = mWindow->findChild<QMenu *>(QStringLiteral("menuAnchorColor"))->menuAction();
        const auto enabled = [this, menu, colors] {
            emit menu->aboutToShow();
            const QList<bool> states{
                colors->isEnabled(),
                mWindow->Action("actionEditRowAnchorNote")->isEnabled(),
                mWindow->Action("actionRemoveAnchor")->isEnabled(),
                mWindow->Action("actionNextAnchor")->isEnabled(),
            };
            emit menu->aboutToHide();
            return states;
        };
        Table()->clearSelection();
        QCOMPARE(enabled(), (QList<bool>{false, false, false, false}));
        Table()->selectRow(0);
        QCOMPARE(enabled(), (QList<bool>{true, false, false, false}));
        mWindow->Trigger("actionAnchorColor3");
        QCOMPARE(enabled(), (QList<bool>{true, true, true, true}));
        QVERIFY(mWindow->Action("actionAnchorColor3")->isChecked());
        QVERIFY(!mWindow->Action("actionAnchorColor1")->isChecked());
        Table()->selectRow(1);
        QCOMPARE(enabled(), (QList<bool>{true, false, false, true}));
        // While the menu is closed, the shortcuts work and can say why there is nothing to do.
        QVERIFY(mWindow->Action("actionRemoveAnchor")->isEnabled());
    }

    void TestHideValueSurvivesSaveAndLoad()
    {
        QVERIFY(Open(LINES));
        const auto hidden = [this] { return 3 - mWindow->activeSession()->FilterProxy()->rowCount(); };
        const std::unique_ptr<QMenu> menu(mWindow->findChild<RowActions *>()->CreateRowMenu(1, 0));
        for (QAction *const entry : menu->actions())
        {
            if (entry->text().startsWith(QStringLiteral("Hide")))
            {
                entry->trigger();
            }
        }
        QCOMPARE(hidden(), 1);

        const QString path = mDir->filePath(QStringLiteral("session.json"));
        loglib::SaveConfiguration(
            SavedConfigurationOf(*mWindow->activeSession()), logapp::QStringToFsPath(path), loglib::SaveScope::Full
        );
        mWindow->activeSession()->Filters().Clear();
        QCOMPARE(hidden(), 0);
        mWindow->activeSession()->Loader()->ApplyConfiguration(
            loglib::LoadConfiguration(logapp::QStringToFsPath(path)), path
        );
        QTRY_COMPARE(hidden(), 1);
    }

    void TestShowOnlyKeepsTheRowsWithTheValueOfTheCell_data()
    {
        QTest::addColumn<QString>("key");
        QTest::addColumn<int>("row");
        QTest::addColumn<int>("shown");
        QTest::newRow("integer") << QStringLiteral("count") << 0 << 2;
        QTest::newRow("large integer") << QStringLiteral("large") << 1 << 1;
        QTest::newRow("fraction") << QStringLiteral("ratio") << 0 << 2;
        QTest::newRow("true") << QStringLiteral("flag") << 0 << 1;
        QTest::newRow("false") << QStringLiteral("flag") << 1 << 2;
        QTest::newRow("level") << QStringLiteral("level") << 1 << 1;
        QTest::newRow("text") << QStringLiteral("msg") << 2 << 1;
        // There is nothing to filter by in a cell without a value.
        QTest::newRow("missing") << QStringLiteral("extra") << 1 << -1;
    }

    void TestShowOnlyKeepsTheRowsWithTheValueOfTheCell()
    {
        QFETCH(const QString, key);
        QFETCH(const int, row);
        QFETCH(const int, shown);
        QVERIFY(Open(
            R"({"level":"info","msg":"one","count":1,"large":1,"ratio":0.5,"flag":true,"extra":7}
{"level":"error","msg":"two","count":1,"large":18446744073709551615,"ratio":0.5,"flag":false}
{"level":"info","msg":"three","count":3,"large":3,"ratio":2.5,"flag":false}
)"
        ));
        const LogSession *const session = mWindow->activeSession();
        const std::vector<loglib::Column> &columns = session->Model()->Layout().Columns();
        const auto found = std::ranges::find_if(columns, [&key](const loglib::Column &column) {
            return column.keys.front() == key.toStdString();
        });
        QVERIFY(found != columns.end());
        const auto column = static_cast<int>(found - columns.begin());

        const std::unique_ptr<QMenu> menu(mWindow->findChild<RowActions *>()->CreateRowMenu(row, column));
        QAction *show = nullptr;
        for (QAction *const entry : menu->actions())
        {
            if (entry->text().startsWith(QStringLiteral("Show Only")))
            {
                show = entry;
            }
        }
        QCOMPARE(show != nullptr, shown >= 0);
        if (show != nullptr)
        {
            show->trigger();
            QCOMPARE(session->FilterProxy()->rowCount(), shown);
        }
    }

    void TestContextMenuKeyOpensTheRowMenuAtTheCurrentRow()
    {
        QByteArray lines;
        for (int i = 0; i < 500; ++i)
        {
            lines += "{\"msg\":\"row " + QByteArray::number(i) + "\"}\n";
        }
        QVERIFY(Open(lines));
        mWindow->resize(900, 600);
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(&*mWindow));
        Table()->selectRow(400);
        Table()->scrollToTop();
        for (const bool menuKey : {true, false})
        {
            QTest::keyClick(
                Table(), menuKey ? Qt::Key_Menu : Qt::Key_F10, menuKey ? Qt::NoModifier : Qt::ShiftModifier
            );
            auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QVERIFY(menu != nullptr);
            QStringList texts;
            for (const QAction *const entry : menu->actions())
            {
                texts.append(entry->text());
            }
            QVERIFY(texts.contains(QStringLiteral("Show Only \"row 400\"")));
            QVERIFY(texts.contains(QStringLiteral("Show Record Details")));
            const QRect row = Table()->visualRect(Table()->currentIndex());
            QVERIFY(Table()->viewport()->rect().intersects(row));
            menu->close();
        }
    }

    /** A jump to a row and the menu key have to work without the first column. */
    void TestAHiddenFirstColumnDoesNotHideTheCurrentRow()
    {
        QByteArray lines;
        for (int i = 0; i < 500; ++i)
        {
            const QByteArray number = QByteArray::number(i);
            lines += "{\"a\":\"first " + number + "\",\"b\":\"second " + number + "\"}\n";
        }
        QVERIFY(Open(lines));
        mWindow->resize(900, 600);
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(&*mWindow));
        const auto entriesOfMenuKey = [this] {
            QTest::keyClick(Table(), Qt::Key_Menu);
            QStringList texts;
            if (QWidget *const menu = QApplication::activePopupWidget(); menu != nullptr)
            {
                for (const QAction *const entry : menu->actions())
                {
                    texts.append(entry->text());
                }
                menu->close();
            }
            return texts;
        };

        // The user hides the column of the current cell.
        Table()->setCurrentIndex(Table()->model()->index(400, 0));
        mWindow->activeSessionView()->Columns().SetVisible(0, false);
        Table()->scrollToTop();
        QVERIFY(entriesOfMenuKey().contains(QStringLiteral("Show Only \"second 400\"")));

        mWindow->activeSessionView()->Navigator().SelectSourceRow(300);
        QVERIFY(Table()->viewport()->rect().intersects(Table()->visualRect(Table()->currentIndex())));
        mWindow->Trigger("actionCopyCell");
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("second 300"));
        QVERIFY(entriesOfMenuKey().contains(QStringLiteral("Show Only \"second 300\"")));
    }

    void TestTheFieldMenuCopiesAndFilters()
    {
        QVERIFY(Open(LINES));
        auto *const dock = mWindow->findChild<RecordDetailDock *>();
        emit dock->visibilityChanged(true);
        dock->ShowSourceRow(1);
        auto *const fields = dock->findChild<QTableWidget *>(QStringLiteral("fieldsTable"));
        const auto trigger = [fields](int entry) {
            emit fields->customContextMenuRequested(fields->visualItemRect(fields->item(0, 1)).center());
            auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            QVERIFY(menu != nullptr);
            menu->actions().at(entry)->trigger();
            menu->close();
        };
        const QString value = fields->item(0, 1)->text();
        trigger(0);
        QCOMPARE(QApplication::clipboard()->text(), value);
        trigger(1);
        QCOMPARE(QApplication::clipboard()->text(), fields->item(0, 0)->text() + QStringLiteral(": ") + value);
        trigger(3);
        QCOMPARE(mWindow->activeSession()->FilterProxy()->rowCount(), 1);
    }

    void TestTheMenuOfParseErrorsCopies()
    {
        auto *const dock = mWindow->findChild<ParseErrorsDock *>();
        mWindow->activeSession()->ReportErrors(QStringLiteral("Title"), MessagesAsParseErrors({"broken"}));
        auto *const list = dock->findChild<QListView *>(QStringLiteral("parseErrorsList"));
        const auto row = [list](int number) { return list->model()->index(number, 0); };
        list->setCurrentIndex(row(1));
        emit list->customContextMenuRequested(list->visualRect(row(0)).center());
        QVERIFY(QApplication::activePopupWidget() == nullptr);
        emit list->customContextMenuRequested(list->visualRect(row(1)).center());
        auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu != nullptr);
        menu->actions().at(0)->trigger();
        QVERIFY(QApplication::clipboard()->text().endsWith(row(1).data().toString()));
        // This error is not about a line.
        QVERIFY(!menu->actions().at(1)->isEnabled());
        menu->close();
    }

    void TestTheMenuOfParseErrorsGoesToTheLine()
    {
        auto *const dock = mWindow->findChild<ParseErrorsDock *>();
        mWindow->activeSession()->ReportErrors(
            QStringLiteral("Title"), {{.firstLine = 12, .lastLine = 12, .message = "broken"}}
        );
        auto *const list = dock->findChild<QListView *>(QStringLiteral("parseErrorsList"));
        const QSignalSpy activated(dock, &ParseErrorsDock::errorActivated);
        list->setCurrentIndex(list->model()->index(1, 0));
        emit list->customContextMenuRequested(list->visualRect(list->model()->index(1, 0)).center());
        auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu != nullptr);
        QVERIFY(menu->actions().at(1)->isEnabled());
        menu->actions().at(1)->trigger();
        menu->close();
        QCOMPARE(activated.size(), 1);
        QCOMPARE(activated.at(0).at(1).toULongLong(), 12ULL);
    }

    void TestTheMenuOfTheOverviewRailHidesIt()
    {
        auto *const rail = mWindow->activeSessionView()->findChild<OverviewRailWidget *>();
        QContextMenuEvent request(QContextMenuEvent::Mouse, QPoint(1, 1), rail->mapToGlobal(QPoint(1, 1)));
        QApplication::sendEvent(rail, &request);
        auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu != nullptr);
        menu->actions().constFirst()->trigger();
        menu->close();
        QVERIFY(!mWindow->Action("actionToggleOverviewRail")->isChecked());
        QVERIFY(!TestSettings().ShowOverviewRail());
    }

    void TestTheOverviewRailCanBeHiddenAndShownAgain()
    {
        const std::unique_ptr<QMenu> menu(mWindow->createPopupMenu());
        QAction *const toggle = mWindow->Action("actionToggleOverviewRail");
        QVERIFY(menu->actions().contains(toggle));
        QVERIFY(toggle->isChecked());
        emit mWindow->activeSessionView()->findChild<OverviewRailWidget *>()->hideRequested();
        QVERIFY(!toggle->isChecked());
        QVERIFY(!TestSettings().ShowOverviewRail());
    }

    void TestAHiddenStreamToolbarStaysHidden()
    {
        QAction *const toggle = mWindow->Action("actionToggleStreamToolbar");
        const auto *const toolbar = mWindow->findChild<QToolBar *>(QStringLiteral("streamToolbar"));
        QVERIFY(toolbar != nullptr);
        QVERIFY(!toggle->isEnabled());
        QVERIFY(logapp::DisabledReason(toggle) == QStringLiteral("This tab has no running stream."));
        QVERIFY(Follow(LINES));
        QVERIFY(!toolbar->isHidden());
        QVERIFY(toggle->isEnabled());
        toggle->trigger();
        QVERIFY(toolbar->isHidden());

        // Each of these changes the session, after which the controls take its state again.
        mWindow->Trigger("actionPauseStream");
        QVERIFY(toolbar->isHidden());
        mWindow->Trigger("actionPauseStream");
        mWindow->Trigger("actionNewTab");
        mWindow->Trigger("actionPreviousTab");
        QVERIFY(mWindow->activeSession()->Source().IsLive());
        QVERIFY(toolbar->isHidden());
        QVERIFY(!TestSettings().ShowStreamToolbar());

        toggle->trigger();
        QVERIFY(!toolbar->isHidden());
        // The program hides the toolbar here, which must not count as a choice.
        mWindow->Trigger("actionStopStream");
        QTRY_VERIFY_WITH_TIMEOUT(!mWindow->activeSession()->Source().IsActive(), TIMEOUT_MS);
        QVERIFY(toolbar->isHidden());
        QVERIFY(TestSettings().ShowStreamToolbar());
    }

    void TestASavedLayoutDoesNotShowTheStreamToolbarWithoutAStream()
    {
        QVERIFY(Follow(LINES));
        TestWindow other(&*mTheme);
        SavedWindow saved = other.CaptureWindow();
        saved.dockState = mWindow->saveState();
        QVERIFY(other.RestoreWindow(saved).isEmpty());
        const auto *const toolbar = other.findChild<QToolBar *>(QStringLiteral("streamToolbar"));
        QVERIFY(toolbar != nullptr);
        QVERIFY(toolbar->isHidden());
    }

    void TestTheMenuOfTheToolbarHasTheOrderOfView()
    {
        const std::unique_ptr<QMenu> popup(mWindow->createPopupMenu());
        const auto *const view = mWindow->findChild<QMenu *>(QStringLiteral("menuView"));
        QVERIFY(view != nullptr);
        QList<QAction *> popupActions = popup->actions();
        popupActions.removeIf([](const QAction *action) { return action->isSeparator(); });
        QList<QAction *> viewActions = view->actions();
        viewActions.removeIf([&popupActions](QAction *action) { return !popupActions.contains(action); });
        QCOMPARE(popupActions, viewActions);
        for (const QAction *const action : view->actions())
        {
            QVERIFY2(!action->isCheckable() || !action->isIconVisibleInMenu(), qPrintable(action->text()));
        }
    }

    void TestGoToLineAsksForTheLineAndGoesThere()
    {
        QVERIFY(Open("{\"n\":1}\n{\"n\":2}\n{\"n\":3}\n"));
        // The dialog runs a loop of its own, so the answer has to wait inside it.
        const auto answer = [](const QString &line, QString *offered) {
            QTimer::singleShot(0, qApp, [line, offered] {
                auto *const dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog != nullptr);
                *offered = dialog->textValue();
                dialog->setTextValue(line);
                dialog->accept();
            });
        };
        QString offered;
        answer(QStringLiteral("3"), &offered);
        mWindow->Trigger("actionGotoLine");
        QCOMPARE(Table()->currentIndex().row(), 2);
        QVERIFY(offered.isEmpty());

        // The next time the dialog offers the line of the last time.
        answer(QStringLiteral("1"), &offered);
        mWindow->Trigger("actionGotoLine");
        QCOMPARE(Table()->currentIndex().row(), 0);
        QCOMPARE(offered, QStringLiteral("3"));
    }

    void TestTheMenuOfATabHasItsCommands()
    {
        QVERIFY(Open(LINES));
        const QString path = QDir::toNativeSeparators(mDir->filePath(QStringLiteral("a.jsonl")));
        mWindow->Tabs()->AddTab();
        auto *const menus = mWindow->findChild<TabMenus *>();
        QCOMPARE(menus->CreateTabMenu(2), nullptr);
        const auto entry = [](const QMenu &menu, const char *name) {
            return menu.findChild<QAction *>(QString::fromLatin1(name));
        };

        const std::unique_ptr<QMenu> file(menus->CreateTabMenu(0));
        QApplication::clipboard()->clear();
        entry(*file, "actionCopyPath")->trigger();
        QVERIFY(QApplication::clipboard()->text().endsWith(path));
        UrlRecorder recorder;
        QDesktopServices::setUrlHandler(QStringLiteral("file"), &recorder, "Open");
        entry(*file, "actionOpenContainingFolder")->trigger();
        QDesktopServices::unsetUrlHandler(QStringLiteral("file"));
        QCOMPARE(QDir(recorder.opened.front().toLocalFile()).canonicalPath(), QDir(mDir->path()).canonicalPath());

        const std::unique_ptr<QMenu> blank(menus->CreateTabMenu(1));
        QVERIFY(!entry(*blank, "actionCopyPath")->isEnabled());
        QVERIFY(!entry(*blank, "actionOpenContainingFolder")->isEnabled());
        QVERIFY(!entry(*blank, "actionCloseTabsToTheRight")->isEnabled());
        QVERIFY(entry(*blank, "actionCloseOtherTabs")->isEnabled());

        entry(*file, "actionClearThisTab")->trigger();
        QCOMPARE(mWindow->Tabs()->count(), 2);
        QVERIFY(mWindow->Tabs()->SessionAt(0)->IsBlank());
        entry(*file, "actionCloseTabsToTheRight")->trigger();
        QCOMPARE(mWindow->Tabs()->count(), 1);
        const std::unique_ptr<QMenu> only(menus->CreateTabMenu(0));
        QVERIFY(!entry(*only, "actionCloseOtherTabs")->isEnabled());
    }

    void TestCloseOthersStopsWhenTheUserCancels()
    {
        SessionTabs *const tabs = mWindow->Tabs();
        for (int i = 0; i < 3; ++i)
        {
            tabs->AddTab();
        }
        LogSession *const kept = tabs->SessionAt(0);
        LogSession *const cancelled = tabs->SessionAt(2);
        LogSession *const notAsked = tabs->SessionAt(3);
        for (int i = 0; i < 4; ++i)
        {
            MakeUnsavedChange(*tabs->SessionAt(i));
        }
        const std::unique_ptr<QMenu> menu(mWindow->findChild<TabMenus *>()->CreateTabMenu(0));
        TestPrompts().Clear();
        TestPrompts().AnswerNext(UserPrompts::Answer::Discard);
        TestPrompts().AnswerNext(UserPrompts::Answer::Cancel);
        menu->findChild<QAction *>(QStringLiteral("actionCloseOtherTabs"))->trigger();
        QCOMPARE(TestPrompts().Questions().size(), 2);
        QCOMPARE(tabs->Sessions(), (std::vector<LogSession *>{kept, cancelled, notAsked}));
    }

    void TestTheTabStripOpensItsMenus()
    {
        mWindow->Tabs()->AddTab();
        mWindow->resize(900, 500);
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(&*mWindow));
        QTabBar *const strip = mWindow->Tabs()->tabBar();
        const auto popupName = [] {
            QWidget *const menu = QApplication::activePopupWidget();
            const QString name = menu != nullptr ? menu->objectName() : QString();
            if (menu != nullptr)
            {
                menu->close();
            }
            return name;
        };
        QTest::keyClick(strip, Qt::Key_F10, Qt::ShiftModifier);
        QCOMPARE(popupName(), QStringLiteral("tabMenu"));
        QTest::keyClick(strip, Qt::Key_Menu);
        QCOMPARE(popupName(), QStringLiteral("tabMenu"));

        const QPoint beside(mWindow->Tabs()->width() - 5, strip->geometry().center().y());
        QContextMenuEvent click(QContextMenuEvent::Mouse, beside, mWindow->Tabs()->mapToGlobal(beside));
        QApplication::sendEvent(mWindow->Tabs(), &click);
        QCOMPARE(popupName(), QStringLiteral("tabStripMenu"));
    }

    void TestTheCloseButtonIsRedOnlyUnderTheMouse()
    {
        const DarkOutlineStyle style;
        const auto redness = [&style](QStyle::State state) {
            QImage image(16, 16, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::white);
            QStyleOption option;
            option.rect = image.rect();
            option.state = state;
            option.palette = QPalette(QColor(Qt::white));
            QPainter painter(&image);
            style.drawPrimitive(QStyle::PE_IndicatorTabClose, &option, &painter);
            const QColor center = image.pixelColor(8, 8);
            return center.red() - center.green();
        };
        QCOMPARE(redness(QStyle::State_Enabled), 0);
        QVERIFY(redness(QStyle::State_Enabled | QStyle::State_MouseOver) > 100);
    }

    void TestAnchorsPanelSetsColorsAndCopiesNotes()
    {
        QVERIFY(Open(LINES));
        AnchorManager *const anchors = mWindow->activeSession()->Anchors();
        const AnchorManager::Key key = mWindow->activeSession()->Model()->Anchors().KeyOf(1).value();
        anchors->SetAnchor(key, 0);
        anchors->SetAnchorNote(key, "look here");
        auto *const dock = mWindow->findChild<AnchorsDock *>();
        emit dock->visibilityChanged(true);
        auto *const list = dock->findChild<QTreeWidget *>();
        QCOMPARE(list->topLevelItemCount(), 1);

        const auto entry = [list](const QString &text) {
            emit list->customContextMenuRequested(list->visualItemRect(list->topLevelItem(0)).center());
            for (QAction *const action : QApplication::activePopupWidget()->findChildren<QAction *>())
            {
                if (action->text() == text)
                {
                    return action;
                }
            }
            return static_cast<QAction *>(nullptr);
        };
        entry(QStringLiteral("Copy Note"))->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("look here"));
        QApplication::activePopupWidget()->close();
        entry(logapp::AnchorColorName(*mTheme, 4))->trigger();
        QApplication::activePopupWidget()->close();
        QCOMPARE(int{anchors->ColorFor(key).value()}, 4);
        QCOMPARE(anchors->NoteFor(key).value(), std::string("look here"));
    }

    void TestTheMenuOfTheAnchorsPanelJumpsEditsAndRemoves()
    {
        QVERIFY(Open(LINES));
        const LogSession *const session = mWindow->activeSession();
        AnchorManager *const anchors = session->Anchors();
        for (const int row : {0, 2})
        {
            anchors->SetAnchor(session->Model()->Anchors().KeyOf(row).value(), 0);
        }
        auto *const dock = mWindow->findChild<AnchorsDock *>();
        emit dock->visibilityChanged(true);
        auto *const list = dock->findChild<QTreeWidget *>();
        QCOMPARE(list->topLevelItemCount(), 2);
        const auto choose = [list](const QString &text) {
            emit list->customContextMenuRequested(list->visualItemRect(list->topLevelItem(1)).center());
            auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (menu == nullptr)
            {
                return false;
            }
            bool found = false;
            for (QAction *const action : menu->actions())
            {
                if (action->text() == text)
                {
                    found = true;
                    action->trigger();
                }
            }
            menu->close();
            return found;
        };

        QVERIFY(choose(QStringLiteral("Jump to Anchor")));
        QCOMPARE(Table()->currentIndex().row(), 2);
        QVERIFY(choose(QStringLiteral("Edit Note\u2026")));
        QCOMPARE(list->currentItem(), list->topLevelItem(1));
        QVERIFY(list->findChild<QLineEdit *>() != nullptr);

        // The entry is for all selected anchors.
        list->selectAll();
        QVERIFY(choose(QStringLiteral("Remove 2 Anchors")));
        QCOMPARE(anchors->Count(), 0);
    }

    void TestAboutShowsTheVersion()
    {
        QCoreApplication::setApplicationVersion(QStringLiteral("7.8.9"));
        mWindow->Trigger("actionAbout");
        const auto *const about = mWindow->findChild<AboutDialog *>();
        QVERIFY(about != nullptr && !about->isHidden());
        const QString details = about->findChild<QLabel *>(QStringLiteral("aboutDetails"))->text();
        QVERIFY(details.contains(QStringLiteral("7.8.9")));
        QVERIFY(details.contains(QString::fromLatin1(qVersion())));
        about->findChild<QPushButton *>(QStringLiteral("aboutCopyButton"))->click();
        QCOMPARE(QApplication::clipboard()->text(), details);

        // Choosing it again shows the same dialog.
        mWindow->Trigger("actionAbout");
        QCOMPARE(mWindow->findChildren<AboutDialog *>().size(), 1);
    }

    void TestHelpOpensThePagesOfTheProject()
    {
        UrlRecorder browser;
        QDesktopServices::setUrlHandler(QStringLiteral("https"), &browser, "Open");
        mWindow->Trigger("actionDocumentation");
        mWindow->Trigger("actionReportProblem");
        QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
        QCOMPARE(browser.opened.size(), 2);
        for (const auto &[name, url] :
             {std::pair("actionDocumentation", browser.opened[0]), std::pair("actionReportProblem", browser.opened[1])})
        {
            QCOMPARE(url.host(), QStringLiteral("github.com"));
            QVERIFY(!url.hasQuery());
            QVERIFY(mWindow->Action(name)->toolTip().contains(url.toString()));
        }
    }

    void TestDisabledCommandsSayWhy()
    {
        const auto checkAll = [this] {
            // Some menus make new submenus then, so only the ones in the bar are kept in the loop.
            for (const QAction *const entry : mWindow->menuBar()->actions())
            {
                emit entry->menu()->aboutToShow();
            }
            int disabled = 0;
            for (const QAction *const action : mWindow->findChildren<QAction *>())
            {
                // Text fields have actions of their own, and an entry that is only a note is its own explanation.
                if (action->isEnabled() || action->isSeparator() || action->objectName().isEmpty() ||
                    qobject_cast<QLineEdit *>(action->parent()) != nullptr)
                {
                    continue;
                }
                ++disabled;
                const QString reason = logapp::DisabledReason(action);
                QVERIFY2(!reason.isEmpty(), qPrintable(action->objectName()));
                QVERIFY2(action->toolTip().endsWith(QLatin1Char('\n') + reason), qPrintable(action->toolTip()));
                QCOMPARE(action->statusTip(), reason);
            }
            QVERIFY(disabled > 0);
        };
        checkAll();
        const QAction *const save = mWindow->Action("actionSaveSession");

        QVERIFY(Follow(LINES));
        checkAll();
        for (const char *const name : {"actionLoadConfiguration", "actionSaveConfiguration", "actionSaveSession"})
        {
            QCOMPARE(logapp::DisabledReason(mWindow->Action(name)), QStringLiteral("Stop the stream first."));
        }
        for (const char *const name : {"actionExportFilteredRows", "actionExportSessionBundle", "actionPreferences"})
        {
            QVERIFY2(mWindow->Action(name)->isEnabled(), name);
        }
        for (const QMenu *const menu : mWindow->menuBar()->findChildren<QMenu *>())
        {
            QVERIFY2(menu->toolTipsVisible(), qPrintable(menu->title()));
        }

        // The header can still hide, filter and sort, but not edit a column.
        QHeaderView *const header = Table()->horizontalHeader();
        QCOMPARE(header->contextMenuPolicy(), Qt::CustomContextMenu);
        QVERIFY(!header->sectionsMovable());
        const auto headerToolTip = [this] {
            return mWindow->activeSession()->Model()->headerData(0, Qt::Horizontal, Qt::ToolTipRole).toString();
        };
        QVERIFY(headerToolTip().contains(QStringLiteral("cannot be moved")));
        emit header->customContextMenuRequested(QPoint(header->sectionViewportPosition(0) + 1, header->height() / 2));
        auto *const menu = Table()->findChild<QMenu *>();
        QVERIFY(menu != nullptr);
        QStringList disabled;
        for (const QAction *const entry : EntriesOf(menu))
        {
            if (!entry->isEnabled() && !entry->isSeparator() && entry != mWindow->Action("actionClearSort"))
            {
                disabled << logapp::DisabledReason(entry);
            }
        }
        QCOMPARE(disabled, QStringList{QStringLiteral("Stop the stream to change a column.")});
        QVERIFY(menu->toolTipsVisible());
        menu->close();

        mWindow->Trigger("actionStopStream");
        QTRY_VERIFY_WITH_TIMEOUT(!mWindow->activeSession()->Source().IsActive(), TIMEOUT_MS);
        QVERIFY(save->isEnabled());
        // The reason is gone from the tool tip as well.
        QVERIFY(!save->toolTip().contains(QStringLiteral("Stop the stream first.")));
        QVERIFY(header->sectionsMovable());
        QVERIFY(!headerToolTip().contains(QStringLiteral("cannot be moved")));
        checkAll();
    }

    void TestAddToThisTabNeedsALogThatCanTakeFiles()
    {
        const QAction *const add = mWindow->Action("actionAddToThisTab");
        QVERIFY(!add->isEnabled());
        QCOMPARE(logapp::DisabledReason(add), QStringLiteral("This tab has no log to add to. Use Open instead."));
        QVERIFY(Follow(LINES));
        QVERIFY(!add->isEnabled());
        QCOMPARE(logapp::DisabledReason(add), QStringLiteral("A stream cannot take more files."));
    }

    void TestTheLineAboutSeveralLogsGivesEachItsTab()
    {
        QTemporaryDir dir;
        QStringList logs;
        for (const auto &[name, content] :
             {std::pair{"first.jsonl", "{\"a\":1}\nnot json\n"}, std::pair{"second.jsonl", "{\"b\":2}\n"}})
        {
            QFile file(dir.filePath(QString::fromLatin1(name)));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(content);
            logs.append(file.fileName());
        }
        mWindow->Drop(logs);
        auto *const tabs = mWindow->findChild<SessionTabs *>();
        QTRY_VERIFY(!tabs->ActiveSession()->Source().IsActive());
        auto *const split = tabs->ActiveView()->findChild<QPushButton *>(QStringLiteral("mergedLogsSplitButton"));
        QVERIFY(split != nullptr);
        split->click();
        QCOMPARE(tabs->count(), 2);
        for (int i = 0; i < 2; ++i)
        {
            QTRY_VERIFY(!tabs->SessionAt(i)->Source().IsActive());
        }
    }

    void TestAnEmptyTabDisablesTheCommandsThatNeedALog()
    {
        const auto commands = {
            "actionCopy",
            "actionCopyCell",
            "actionSelectAll",
            "actionFindNext",
            "actionFindPrevious",
        };
        for (const char *const name : commands)
        {
            QVERIFY2(!mWindow->Action(name)->isEnabled(), name);
            QCOMPARE(logapp::DisabledReason(mWindow->Action(name)), QStringLiteral("This tab has no log."));
        }
        const QAction *const save = mWindow->Action("actionSaveSession");
        QCOMPARE(logapp::DisabledReason(save), QStringLiteral("There is nothing to save."));
        const LogTableView *const table = Table();
        QVERIFY(table->OverviewRail() == nullptr);

        // A loaded configuration is something to save, also without a log.
        const QTemporaryDir dir;
        loglib::LogConfiguration configuration;
        configuration.columns.push_back({.header = "n", .keys = {"n"}});
        const QString path = dir.filePath(QStringLiteral("view.json"));
        loglib::SaveConfiguration(configuration, path.toStdString(), loglib::SaveScope::Columns);
        mWindow->UseConfiguration(path);
        QTRY_VERIFY(save->isEnabled());
        QVERIFY(!mWindow->Action("actionCopy")->isEnabled());

        QVERIFY(Follow(LINES));
        for (const char *const name : commands)
        {
            QVERIFY2(mWindow->Action(name)->isEnabled(), name);
        }
        QTRY_VERIFY(table->OverviewRail() != nullptr);
    }

    void TestPreferencesOpenDuringALiveTail()
    {
        QByteArray lines;
        for (int row = 0; row < 1500; ++row)
        {
            lines += "{\"level\":\"info\",\"n\":" + QByteArray::number(row) + "}\n";
        }
        QVERIFY(Follow(lines));
        mWindow->Trigger("actionPreferences");
        auto *const editor = mWindow->findChild<PreferencesEditor *>();
        QVERIFY(editor != nullptr);
        QVERIFY(editor->isVisible());

        auto *const themes = editor->findChild<QComboBox *>(QStringLiteral("themeCombo"));
        const QString before = mTheme->ActiveSelection();
        themes->setCurrentIndex(themes->currentIndex() == 1 ? 2 : 1);
        // Only a choice of the user counts, which sends this signal.
        emit themes->activated(themes->currentIndex());
        auto *const retention = editor->findChild<QSpinBox *>(QStringLiteral("retentionLines"));
        QVERIFY(retention != nullptr);
        retention->setValue(1000);
        editor->findChild<QPushButton *>(QStringLiteral("preferencesOkButton"))->click();
        QVERIFY(!editor->isVisible());
        QVERIFY(mTheme->ActiveSelection() != before);

        // The other preferences are saved by the same button. Here they only have to leave the stream alone.
        AppSettings &settings = TestSettings();
        settings.SetShowLevelIcons(!settings.ShowLevelIcons());
        settings.SetHighContrastLevels(!settings.HighContrastLevels());
        settings.SetOverviewRailWidth(OverviewRailWidthMode::Wide);
        settings.SetStreamNewestFirst(true);
        settings.SetFileNewestFirst(true);
        settings.SetAutoDetectRotatedHistory(!settings.AutoDetectRotatedHistory());
        settings.SetMaxRecentSessions(5);

        const LogModel *const model = mWindow->activeSession()->Model();
        QCOMPARE(model->rowCount(), 1000);
        QVERIFY(model->IsStreamingActive());
        QFile file(mDir->filePath(QStringLiteral("tail.jsonl")));
        QVERIFY(file.open(QIODevice::Append));
        file.write("{\"level\":\"info\",\"n\":1500}\n");
        file.close();
        const int column = FindColumnByKeys(*mWindow->activeSession()->Model(), {"n"});
        QTRY_COMPARE_WITH_TIMEOUT(
            Table()->model()->index(0, column).data().toString(), QStringLiteral("1500"), TIMEOUT_MS
        );
        QCOMPARE(model->rowCount(), 1000);
    }

    void TestPluralTextsHaveNoBrackets()
    {
        QVERIFY(Open(LINES));
        LogModel *const model = mWindow->activeSession()->Model();
        const auto mismatch = [&](const char *column) {
            const int index = FindColumnByKeys(*mWindow->activeSession()->Model(), {column});
            model->Table().SetColumnType(static_cast<std::size_t>(index), loglib::ColumnType::Boolean, false);
            model->RefreshColumnHealth();
            QCoreApplication::processEvents();
            return Button("diagnosticsButton")->text();
        };
        QCOMPARE(mismatch("msg"), QStringLiteral("1 column mismatch"));
        QCOMPARE(mismatch("n"), QStringLiteral("2 column mismatches"));

        const auto report = [&] {
            mWindow->activeSession()->ReportErrors(
                QStringLiteral("Error"), {loglib::ParseError{.message = "bad line"}}
            );
            return Button("parseErrorsStatusButton")->text();
        };
        QCOMPARE(report(), QStringLiteral("1 parse error"));
        QCOMPARE(report(), QStringLiteral("2 parse errors"));

        const auto preview = [&](std::size_t rows) {
            const ExportDialog dialog(
                TestPrompts(), TestRemembered(), rows, 0, QStringLiteral("a"), mDir->path(), /*isLiveTail=*/false
            );
            return dialog.findChild<QLabel *>(QStringLiteral("exportPreviewLabel"))->text();
        };
        QCOMPARE(preview(1), QStringLiteral("Will export 1 row matching the current filter."));
        QCOMPARE(preview(2), QStringLiteral("Will export 2 rows matching the current filter."));
    }
};

QTEST_MAIN(WindowCommandsTest)
#include "window_commands_test.moc"
