/** Tests for the commands of a main window: where they are, how they are named, and which keys they have. */

#include "dialogs/about_dialog.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/export_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "filter_conditions.hpp"
#include "models/anchor_manager.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "test_window.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/table/log_table.hpp>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QDesktopServices>
#include <QFile>
#include <QHash>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QMenuBar>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUrl>

#include <cstddef>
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
            [session] { return session->Model()->rowCount() > 0 && !session->IsSessionActive(); }, TIMEOUT_MS
        );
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
        QSettings().clear();
        TestPrompts().Clear();
        mDir.emplace();
        mTheme.emplace(TestSettings());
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
        const ThemeControl nextTheme(TestSettings());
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
            mWindow->activeSessionView()->SetColumnVisible(column, false);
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
        entry(QStringLiteral("Color 5"))->trigger();
        QApplication::activePopupWidget()->close();
        QCOMPARE(int{anchors->ColorFor(key).value()}, 4);
        QCOMPARE(anchors->NoteFor(key).value(), std::string("look here"));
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

    void TestPluralTextsHaveNoBrackets()
    {
        QVERIFY(Open(LINES));
        LogModel *const model = mWindow->activeSession()->Model();
        const auto mismatch = [&](const char *column) {
            const int index = mWindow->activeSession()->FindColumnIndexByKeys({column});
            model->Table().SetColumnType(static_cast<std::size_t>(index), loglib::ColumnType::Boolean, false);
            model->RefreshColumnHealth();
            QCoreApplication::processEvents();
            return Button("diagnosticsButton")->text();
        };
        QCOMPARE(mismatch("msg"), QStringLiteral("1 column mismatch"));
        QCOMPARE(mismatch("n"), QStringLiteral("2 column mismatches"));

        auto *const errors = mWindow->findChild<ParseErrorsDock *>();
        const auto report = [&] {
            errors->AppendParseErrorsForSession(
                mWindow->activeSession(), QStringLiteral("Error"), {loglib::ParseError{.message = "bad line"}}, {}
            );
            return Button("parseErrorsStatusButton")->text();
        };
        QCOMPARE(report(), QStringLiteral("1 parse error"));
        QCOMPARE(report(), QStringLiteral("2 parse errors"));

        const auto preview = [&](std::size_t rows) {
            const ExportDialog dialog(TestPrompts(), rows, 0, QStringLiteral("a"), mDir->path(), /*isLiveTail=*/false);
            return dialog.findChild<QLabel *>(QStringLiteral("exportPreviewLabel"))->text();
        };
        QCOMPARE(preview(1), QStringLiteral("Will export 1 row matching the current filter."));
        QCOMPARE(preview(2), QStringLiteral("Will export 2 rows matching the current filter."));
    }
};

QTEST_MAIN(WindowCommandsTest)
#include "window_commands_test.moc"
