/** Tests for using a main window with the keyboard. They send real keys to a window that is shown. */

#include "docks/anchors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "models/anchor_manager.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "tabs/session_tabs.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "views/find_bar.hpp"
#include "views/find_record_widget.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "window/main_toolbar.hpp"
#include "window/window_docks.hpp"

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QDockWidget>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPoint>
#include <QPushButton>
#include <QStatusBar>
#include <QTabBar>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

#include <optional>
#include <string>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr int TIMEOUT_MS = 60000;

constexpr auto LINES = R"({"level":"info","msg":"one"}
{"level":"error","msg":"two"}
{"level":"info","msg":"three"}
{"level":"error","msg":"four"}
{"level":"info","msg":"five"}
)";

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class WindowKeyboardTest : public QObject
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
        LogSession *const session = mWindow->ActiveSession();
        session->Loader()->OpenFiles({file.fileName()});
        return QTest::qWaitFor(
            [session] { return session->Model()->rowCount() > 0 && !session->Source().IsActive(); }, TIMEOUT_MS
        );
    }

    [[nodiscard]] LogTableView *Table() const
    {
        return mWindow->ActiveView()->TableView();
    }

    [[nodiscard]] QLineEdit *SearchField() const
    {
        return mWindow->findChild<QLineEdit *>(QStringLiteral("findEdit"));
    }

    [[nodiscard]] QString ResultText() const
    {
        return mWindow->findChild<QLabel *>(QStringLiteral("findMatchCount"))->text();
    }

    /** Presses a key in the widget with the focus, where the user presses it. */
    static void Press(Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        QTest::keyClick(QApplication::focusWidget(), key, modifiers);
    }

    static void Type(const QString &text)
    {
        QTest::keyClicks(QApplication::focusWidget(), text);
    }

    [[nodiscard]] AnchorManager *Anchors() const
    {
        return mWindow->ActiveSession()->Anchors();
    }

    /** Anchors all rows with the keyboard, and gives a note to the first one. */
    void AnchorAllRows() const
    {
        Table()->setFocus();
        Table()->selectAll();
        Press(Qt::Key_2, Qt::ControlModifier);
        QCOMPARE(Anchors()->Count(), 5);
        const auto key = mWindow->ActiveSession()->Model()->Anchors().KeyOf(0);
        QVERIFY(Anchors()->SetAnchorNote(key.value(), "the first"));
    }

    [[nodiscard]] QPushButton *UndoButton() const
    {
        return mWindow->statusBar()->findChild<QPushButton *>(QStringLiteral("undoRemoveAnchorsStatusButton"));
    }

    [[nodiscard]] QDockWidget *Panel(const char *name) const
    {
        return mWindow->findChild<QDockWidget *>(QString::fromLatin1(name));
    }

    [[nodiscard]] QTreeWidget *AnchorList() const
    {
        return mWindow->findChild<QTreeWidget *>(QStringLiteral("anchorsList"));
    }

    [[nodiscard]] int CurrentRow() const
    {
        return Table()->currentIndex().row();
    }

    std::optional<QTemporaryDir> mDir;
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
        mWindow.emplace();
        mWindow->resize(1000, 700);
        mWindow->show();
        mWindow->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&*mWindow));
        QVERIFY(Open(LINES));
        Table()->setFocus();
        QTRY_VERIFY(Table()->hasFocus());
    }

    void cleanup()
    {
        mWindow.reset();
        mDir.reset();
    }

    void TestFindBarIsALineAboveTheTable()
    {
        auto *const bar = mWindow->findChild<FindBar *>();
        const auto top = [this](const QWidget *widget) { return widget->mapTo(&*mWindow, QPoint(0, 0)).y(); };
        QVERIFY(!bar->isVisible());
        const int tableTop = top(Table());
        const int tableHeight = Table()->height();

        Press(Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(SearchField()->hasFocus());
        QVERIFY(bar->height() > 0);
        QVERIFY(bar->height() < 2 * SearchField()->height());
        QTRY_COMPARE(top(Table()), tableTop + bar->height());
        QCOMPARE(top(bar), tableTop);
        QCOMPARE(Table()->height(), tableHeight - bar->height());
        QCOMPARE(bar->width(), mWindow->ActiveView()->width());

        // All tabs share the bar.
        mWindow->Trigger("actionNewTab");
        QVERIFY(bar->isVisible());
        QTRY_COMPARE(top(mWindow->ActiveView()), top(bar) + bar->height());
        mWindow->Trigger("actionPreviousTab");

        SearchField()->setFocus();
        Press(Qt::Key_Escape);
        QVERIFY(!bar->isVisible());
        QVERIFY(Table()->hasFocus());
        QTRY_COMPARE(top(Table()), tableTop);
        QCOMPARE(Table()->height(), tableHeight);
    }

    void TestEscapeClosesTheFindBarFromItsCloseButton()
    {
        Press(Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(SearchField()->hasFocus());
        auto *const close = mWindow->findChild<QToolButton *>(QStringLiteral("findClose"));
        close->setFocus();
        QVERIFY(close->hasFocus());
        Press(Qt::Key_Escape);
        QVERIFY(!SearchField()->isVisible());
        QVERIFY(Table()->hasFocus());
    }

    void TestFindNextWorksWithTheBarClosed()
    {
        // Nothing was searched for yet, so the key asks for it.
        Press(Qt::Key_F3);
        QTRY_VERIFY(SearchField()->hasFocus());
        Type(QStringLiteral("error"));
        Press(Qt::Key_Escape);
        QVERIFY(!SearchField()->isVisible());
        QVERIFY(Table()->hasFocus());

        Press(Qt::Key_F3);
        QCOMPARE(CurrentRow(), 1);
        Press(Qt::Key_F3);
        QCOMPARE(CurrentRow(), 3);
        Press(Qt::Key_F3, Qt::ShiftModifier);
        QCOMPARE(CurrentRow(), 1);
        // The search goes on at the other end.
        Press(Qt::Key_F3, Qt::ShiftModifier);
        QCOMPARE(CurrentRow(), 3);
        Press(Qt::Key_F3);
        QCOMPARE(CurrentRow(), 1);
        QVERIFY(!SearchField()->isVisible());
        QVERIFY(Table()->hasFocus());
    }

    void TestFindNextStaysOnTheOnlyMatch()
    {
        mWindow->findChild<FindRecordWidget *>()->RestoreQuery({.text = QStringLiteral("three")});
        for (const Qt::KeyboardModifiers modifiers : {Qt::NoModifier, Qt::NoModifier, Qt::ShiftModifier})
        {
            Press(Qt::Key_F3, modifiers);
            QCOMPARE(CurrentRow(), 2);
            QVERIFY(!mWindow->statusBar()->currentMessage().contains(QStringLiteral("No matches")));
        }
        QVERIFY(!SearchField()->isVisible());
    }

    void TestFindNextExplainsWhyNothingIsFound()
    {
        auto *const bar = mWindow->findChild<FindRecordWidget *>();
        bar->RestoreQuery({.text = QStringLiteral("not there")});
        Press(Qt::Key_F3);
        QVERIFY(mWindow->statusBar()->currentMessage().contains(QStringLiteral("not there")));
        bar->RestoreQuery({.text = QStringLiteral("(abc"), .mode = FindMode::Regex});
        Press(Qt::Key_F3);
        QVERIFY(mWindow->statusBar()->currentMessage().contains(QStringLiteral("invalid")));
        QVERIFY(!SearchField()->isVisible());
    }

    void TestFindQueryIsKeptPerTab()
    {
        Press(Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(SearchField()->hasFocus());
        Type(QStringLiteral("error"));
        QTRY_COMPARE(ResultText(), QStringLiteral("1 of 2"));

        mWindow->Trigger("actionNewTab");
        QVERIFY(Open(LINES, QStringLiteral("b.jsonl")));
        QVERIFY(SearchField()->text().isEmpty());
        QVERIFY(ResultText().isEmpty());
        SearchField()->setFocus();
        Type(QStringLiteral("not there"));
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));

        mWindow->Trigger("actionPreviousTab");
        QCOMPARE(SearchField()->text(), QStringLiteral("error"));
        QTRY_COMPARE(ResultText(), QStringLiteral("1 of 2"));
        mWindow->Trigger("actionNextTab");
        QCOMPARE(SearchField()->text(), QStringLiteral("not there"));
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
    }

    void TestClearedAnchorsComeBackWithUndo()
    {
        AnchorAllRows();
        const auto before = Anchors()->Entries();
        QVERIFY(!UndoButton()->isVisible());
        Press(Qt::Key_A, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(Anchors()->Count(), 5);

        mWindow->Trigger("actionClearAllAnchors");
        QVERIFY(Anchors()->Empty());
        QVERIFY(UndoButton()->isVisible());
        QCOMPARE(
            mWindow->findChild<QLabel *>(QStringLiteral("removedAnchorsLabel"))->text(),
            QStringLiteral("Removed 5 anchors")
        );
        QTest::mouseClick(UndoButton(), Qt::LeftButton);
        QVERIFY(Anchors()->Entries() == before);
        QVERIFY(!UndoButton()->isVisible());
        QVERIFY(!mWindow->findChild<QAction *>(QStringLiteral("actionUndoRemoveAnchors"))->isEnabled());

        // An anchor that is added later must not be mixed up with old ones.
        mWindow->Trigger("actionClearAllAnchors");
        Table()->selectRow(1);
        Press(Qt::Key_1, Qt::ControlModifier);
        QCOMPARE(Anchors()->Count(), 1);
        QVERIFY(!UndoButton()->isVisible());
        QVERIFY(!mWindow->findChild<QAction *>(QStringLiteral("actionUndoRemoveAnchors"))->isEnabled());
    }

    void TestCtrlZUndoesTypingInTheFindFieldAndAnchorsInTheTable()
    {
        AnchorAllRows();
        mWindow->Trigger("actionClearAllAnchors");
        QVERIFY(Anchors()->Empty());

        Press(Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(SearchField()->hasFocus());
        QTest::keyClicks(SearchField(), QStringLiteral("one"));
        Press(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(SearchField()->text() != QStringLiteral("one"));
        QVERIFY(Anchors()->Empty());

        // An empty field keeps the key too.
        SearchField()->clear();
        SearchField()->setText(QString());
        Press(Qt::Key_Z, Qt::ControlModifier);
        Press(Qt::Key_Z, Qt::ControlModifier);
        Press(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(Anchors()->Empty());

        Table()->setFocus();
        Press(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!Anchors()->Empty());
    }

    void TestEnterOpensTheRecordDetails()
    {
        auto *const details = mWindow->findChild<RecordDetailsDock *>();
        QVERIFY(!details->isVisible());
        Table()->selectRow(2);
        Press(Qt::Key_Return);
        QTRY_VERIFY(details->isVisible());
        QCOMPARE(details->CurrentSourceRow(), 2);
    }

    void TestUndoOfAnchorsBelongsToItsTab()
    {
        AnchorAllRows();
        mWindow->Trigger("actionClearAllAnchors");
        mWindow->Trigger("actionNewTab");
        QVERIFY(!UndoButton()->isVisible());
        QVERIFY(!mWindow->findChild<QAction *>(QStringLiteral("actionUndoRemoveAnchors"))->isEnabled());
        mWindow->Trigger("actionPreviousTab");
        QVERIFY(UndoButton()->isVisible());
        mWindow->Trigger("actionUndoRemoveAnchors");
        QCOMPARE(Anchors()->Count(), 5);
    }

    void TestUndoOfAnchorsIsDroppedWhenAnotherLogOpens()
    {
        AnchorAllRows();
        mWindow->Trigger("actionClearAllAnchors");
        QVERIFY(UndoButton()->isVisible());
        // This adds a file to the log, and the rows of the anchors stay.
        QVERIFY(Open(LINES, QStringLiteral("other.jsonl")));
        QVERIFY(UndoButton()->isVisible());

        LogSession *const session = mWindow->ActiveSession();
        session->Loader()->ReplaceWithFiles({mDir->filePath(QStringLiteral("other.jsonl"))});
        QTRY_VERIFY_WITH_TIMEOUT(session->Model()->rowCount() == 5 && !session->Source().IsActive(), TIMEOUT_MS);
        QVERIFY(!UndoButton()->isVisible());
        QVERIFY(!mWindow->findChild<QAction *>(QStringLiteral("actionUndoRemoveAnchors"))->isEnabled());
        QVERIFY(Anchors()->Empty());
    }

    void TestDeleteRemovesTheSelectedAnchors()
    {
        AnchorAllRows();
        mWindow->findChild<AnchorsDock *>()->show();
        QTRY_COMPARE(AnchorList()->topLevelItemCount(), 5);
        AnchorList()->setFocus();
        AnchorList()->setCurrentItem(AnchorList()->topLevelItem(0));

        // In the note editor, the key belongs to the text.
        Press(Qt::Key_F2);
        QTRY_VERIFY(qobject_cast<QLineEdit *>(QApplication::focusWidget()) != nullptr);
        auto *const editor = qobject_cast<QLineEdit *>(QApplication::focusWidget());
        QCOMPARE(editor->text(), QStringLiteral("the first"));
        editor->setCursorPosition(0);
        Press(Qt::Key_Delete);
        QCOMPARE(editor->text(), QStringLiteral("he first"));
        editor->setCursorPosition(editor->text().size());
        Press(Qt::Key_Delete);
        QCOMPARE(Anchors()->Count(), 5);
        Press(Qt::Key_Return);
        QTRY_VERIFY(AnchorList()->hasFocus());
        QCOMPARE(Anchors()->Entries().front().note, std::string("he first"));

        Press(Qt::Key_Down);
        Press(Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(AnchorList()->selectedItems().size(), 2);
        Press(Qt::Key_Delete);
        QCOMPARE(Anchors()->Count(), 3);
        QCOMPARE(AnchorList()->topLevelItemCount(), 3);
        // The anchor that follows is selected, so the key can be pressed again.
        QCOMPARE(AnchorList()->indexOfTopLevelItem(AnchorList()->currentItem()), 1);
        Press(Qt::Key_Delete);
        QCOMPARE(Anchors()->Count(), 2);

        QTest::mouseClick(UndoButton(), Qt::LeftButton);
        QCOMPARE(Anchors()->Count(), 3);
        mWindow->Trigger("actionUndoRemoveAnchors");
        QCOMPARE(Anchors()->Count(), 5);

        // In the table, the key does nothing.
        Table()->setFocus();
        Press(Qt::Key_Delete);
        QCOMPARE(Anchors()->Count(), 5);
    }

    void TestTheAnchorMenuRemovesTheSelectedAnchors()
    {
        AnchorAllRows();
        mWindow->findChild<AnchorsDock *>()->show();
        QTRY_COMPARE(AnchorList()->topLevelItemCount(), 5);
        AnchorList()->topLevelItem(1)->setSelected(true);
        AnchorList()->topLevelItem(2)->setSelected(true);

        emit AnchorList()
            -> customContextMenuRequested(AnchorList()->visualItemRect(AnchorList()->topLevelItem(1)).center());
        auto *const menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QVERIFY(menu != nullptr);
        QAction *const remove = menu->actions().constLast();
        QCOMPARE(remove->text(), QStringLiteral("Remove 2 Anchors"));
        menu->setActiveAction(remove);
        QTest::keyClick(menu, Qt::Key_Return);
        QCOMPARE(Anchors()->Count(), 3);
        mWindow->Trigger("actionUndoRemoveAnchors");
        QCOMPARE(Anchors()->Count(), 5);
    }

    void TestF2RenamesTheTabFromEverywhere()
    {
        const auto editor = [this] {
            return mWindow->Tabs()->tabBar()->findChild<QLineEdit *>(QStringLiteral("tabRenameEditor"));
        };
        QVERIFY(editor() == nullptr);
        Press(Qt::Key_F2);
        QTRY_VERIFY(editor() != nullptr && editor()->hasFocus());
        Type(QStringLiteral("first"));
        Press(Qt::Key_Return);
        QCOMPARE(mWindow->Tabs()->tabText(0), QStringLiteral("first"));
        QTRY_VERIFY(editor() == nullptr);

        Press(Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(SearchField()->hasFocus());
        Press(Qt::Key_F2);
        QTRY_VERIFY(editor() != nullptr && editor()->hasFocus());
        Press(Qt::Key_Escape);
        QCOMPARE(mWindow->Tabs()->tabText(0), QStringLiteral("first"));
    }

    void TestF8JumpsBetweenAnchors()
    {
        Table()->selectRow(1);
        Press(Qt::Key_1, Qt::ControlModifier);
        Table()->selectRow(3);
        Press(Qt::Key_1, Qt::ControlModifier);
        Press(Qt::Key_F8);
        QCOMPARE(CurrentRow(), 1);
        Press(Qt::Key_F8);
        QCOMPARE(CurrentRow(), 3);
        Press(Qt::Key_F8, Qt::ShiftModifier);
        QCOMPARE(CurrentRow(), 1);
    }

    void TestTabLeavesTheLogTable()
    {
        Table()->setCurrentIndex(Table()->model()->index(1, 0));
        Press(Qt::Key_Right);
        QCOMPARE(Table()->currentIndex(), Table()->model()->index(1, 1));
        Press(Qt::Key_Tab);
        QVERIFY(!Table()->hasFocus());
        QCOMPARE(Table()->currentIndex(), Table()->model()->index(1, 1));
        Press(Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY(Table()->hasFocus());
        Press(Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY(!Table()->hasFocus());
    }

    void TestF6VisitsEveryVisiblePane()
    {
        // The record details are behind the anchors.
        auto *const details = Panel("recordDetailDock");
        auto *const anchors = Panel("anchorsDock");
        mWindow->tabifyDockWidget(details, anchors);
        details->show();
        mWindow->Trigger("actionToggleHistogram");
        mWindow->Trigger("actionToggleAnchors");
        Press(Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(SearchField()->hasFocus());
        QTRY_VERIFY(details->visibleRegion().isEmpty());

        const QList<const QWidget *> panes{
            SearchField(),
            Table(),
            anchors,
            Panel("histogramDock"),
            mWindow->findChild<MainToolbar *>(),
            mWindow->Tabs()->tabBar(),
        };
        const auto isIn = [](const QWidget *pane) {
            const QWidget *const focused = QApplication::focusWidget();
            return pane == focused || pane->isAncestorOf(focused);
        };
        for (qsizetype i = 1; i <= panes.size(); ++i)
        {
            Press(Qt::Key_F6);
            QVERIFY2(isIn(panes[i % panes.size()]), qPrintable(QStringLiteral("forward %1").arg(i)));
        }
        for (qsizetype i = panes.size() - 1; i >= 0; --i)
        {
            Press(Qt::Key_F6, Qt::ShiftModifier);
            QVERIFY2(isIn(panes[i]), qPrintable(QStringLiteral("backward %1").arg(i)));
        }

        // What is hidden is skipped.
        Press(Qt::Key_Escape);
        QVERIFY(Table()->hasFocus());
        anchors->close();
        details->close();
        Press(Qt::Key_F6);
        QVERIFY(isIn(Panel("histogramDock")));
        Press(Qt::Key_F6, Qt::ShiftModifier);
        QVERIFY(Table()->hasFocus());
        Press(Qt::Key_F6, Qt::ShiftModifier);
        QVERIFY(isIn(mWindow->Tabs()->tabBar()));
    }

    void TestF6GoesToTheTableIfNothingHasTheFocus()
    {
        QApplication::focusWidget()->clearFocus();
        QVERIFY(QApplication::focusWidget() == nullptr);
        QTest::keyClick(&*mWindow, Qt::Key_F6);
        QVERIFY(Table()->hasFocus());
    }

    void TestToolbarButtonsWorkWithTheKeyboard()
    {
        auto *const toolbar = mWindow->findChild<MainToolbar *>();
        mWindow->Tabs()->tabBar()->setFocus();
        Press(Qt::Key_F6, Qt::ShiftModifier);
        QVERIFY(toolbar->isAncestorOf(QApplication::focusWidget()));
        QAction *const find = mWindow->findChild<QAction *>(QStringLiteral("actionToggleFind"));
        const auto *const button = toolbar->widgetForAction(find);
        for (int i = 0; i < toolbar->actions().size() && QApplication::focusWidget() != button; ++i)
        {
            Press(Qt::Key_Tab);
        }
        QCOMPARE(QApplication::focusWidget(), button);
        Press(Qt::Key_Space);
        QTRY_VERIFY(SearchField()->hasFocus());
    }

    void TestPanelShortcutMovesTheFocus_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<int>("key");
        QTest::newRow("anchors") << QStringLiteral("anchorsDock") << int{Qt::Key_K};
        QTest::newRow("record details") << QStringLiteral("recordDetailDock") << int{Qt::Key_I};
        QTest::newRow("histogram") << QStringLiteral("histogramDock") << int{Qt::Key_H};
        QTest::newRow("parse errors") << QStringLiteral("parseErrorsDock") << 0;
    }

    void TestPanelShortcutMovesTheFocus()
    {
        QFETCH(const QString, name);
        QFETCH(const int, key);
        auto *const panel = mWindow->findChild<QDockWidget *>(name);
        const auto toggle = [key, this] {
            if (key == 0)
            {
                mWindow->Trigger("actionToggleParseErrors");
                return;
            }
            Press(static_cast<Qt::Key>(key), Qt::ControlModifier);
        };
        const auto hasFocus = [panel] {
            const QWidget *const focused = QApplication::focusWidget();
            return panel == focused || panel->isAncestorOf(focused);
        };
        toggle();
        QVERIFY(panel->isVisible());
        QVERIFY(hasFocus());
        toggle();
        QVERIFY(!panel->isVisible());
        QVERIFY(Table()->hasFocus());

        // Closing it with its own button does the same.
        toggle();
        QVERIFY(hasFocus());
        panel->close();
        QVERIFY(Table()->hasFocus());

        // The focus stays where it is if the panel does not have it.
        toggle();
        mWindow->Tabs()->tabBar()->setFocus();
        panel->close();
        QVERIFY(mWindow->Tabs()->tabBar()->hasFocus());
    }

    void TestRecordDetailsWithARowFocusItsFields()
    {
        Table()->selectRow(2);
        Press(Qt::Key_I, Qt::ControlModifier);
        const auto *const fields = mWindow->findChild<QTableWidget *>(QStringLiteral("fieldsTable"));
        QTRY_VERIFY(fields->isVisible());
        QTRY_VERIFY(fields->hasFocus());
    }

    void TestAPanelThatOpensOnItsOwnLeavesTheFocus()
    {
        mWindow->findChild<WindowDocks *>()->RevealParseErrors();
        QTRY_VERIFY(Panel("parseErrorsDock")->isVisible());
        QVERIFY(Table()->hasFocus());
    }
};

QTEST_MAIN(WindowKeyboardTest)
#include "window_keyboard_test.moc"
