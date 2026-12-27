/** Tests for the commands of a main window: where they are, how they are named, and which keys they have. */

#include "dialogs/about_dialog.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/export_dialog.hpp"
#include "docks/parse_errors_dock.hpp"
#include "filter_conditions.hpp"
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
#include <QChar>
#include <QClipboard>
#include <QDesktopServices>
#include <QFile>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QList>
#include <QMenu>
#include <QMenuBar>
#include <QPushButton>
#include <QSet>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <cstddef>
#include <optional>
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

/** Returns the underlined letter of an entry in upper case, or a null character if it has none. */
QChar AccessKey(const QAction &entry)
{
    const QKeySequence keys = QKeySequence::mnemonic(entry.text());
    return keys.isEmpty() ? QChar() : QChar(static_cast<char16_t>(keys[0].key()));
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

    void TestMenusHaveNoColumnsAndNoEqualAccessKeys()
    {
        QVERIFY(Open(LINES));
        QSet<QChar> keysOfMenus;
        for (const QAction *const menuAction : mWindow->menuBar()->actions())
        {
            const QChar key = AccessKey(*menuAction);
            QVERIFY2(!key.isNull() && !keysOfMenus.contains(key), qPrintable(menuAction->text()));
            keysOfMenus.insert(key);

            QSet<QChar> keysOfEntries;
            for (const QAction *const entry : menuAction->menu()->actions())
            {
                if (const QChar entryKey = AccessKey(*entry); !entryKey.isNull())
                {
                    QVERIFY2(!keysOfEntries.contains(entryKey), qPrintable(entry->text()));
                    keysOfEntries.insert(entryKey);
                }
            }
        }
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
