/** Tests for the row menu and the anchor shortcuts of the selected tab. */

#include "commands/filter_controller.hpp"
#include "commands/row_actions.hpp"
#include "docks/anchors_dock.hpp"
#include "models/anchor_manager.hpp"
#include "session/log_session.hpp"
#include "test_services.hpp"
#include "test_tab.hpp"
#include "theme/theme_control.hpp"

#include <QAction>
#include <QApplication>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

#include <memory>
#include <optional>
#include <string>

using namespace logapp;

using namespace apptest_support;

namespace
{

constexpr auto LINES = "{\"n\":0}\n{\"n\":1}\n{\"n\":2}\n";

/** Types a text into the note dialog as soon as it opens, and closes it. */
void AnswerNoteDialog(const QString &text, bool accept = true)
{
    QTimer::singleShot(0, qApp, [text, accept] {
        auto *const dialog = qobject_cast<QInputDialog *>(QApplication::activeModalWidget());
        QVERIFY(dialog != nullptr);
        dialog->setTextValue(text);
        dialog->done(accept ? QDialog::Accepted : QDialog::Rejected);
    });
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class RowActionsTest : public QObject
{
    Q_OBJECT

private:
    [[nodiscard]] QAction *Action(const QString &shortcut) const
    {
        const QList<QAction *> actions = mWindow->actions();
        for (QAction *const action : actions)
        {
            if (action->shortcut() == QKeySequence(shortcut))
            {
                return action;
            }
        }
        return nullptr;
    }

    [[nodiscard]] QAction *NamedAction(const char *name) const
    {
        return mActions->findChild<QAction *>(QString::fromLatin1(name));
    }

    void Select(int row) const
    {
        mTab->Table()->selectRow(row);
    }

    [[nodiscard]] AnchorManager::Key Key(int row) const
    {
        return mTab->Model()->Anchors().KeyOf(row).value();
    }

    [[nodiscard]] std::string Note(int row) const
    {
        return mTab->session.Anchors()->NoteFor(Key(row)).value_or(std::string("none"));
    }

    /** Whether the window leaves F4 to the widget with the focus. */
    [[nodiscard]] bool LeavesF4ToWidget()
    {
        QKeyEvent event(QEvent::ShortcutOverride, Qt::Key_F4, Qt::NoModifier);
        event.ignore();
        QCoreApplication::sendEvent(&*mWindow, &event);
        return event.isAccepted();
    }

    std::optional<TestTab> mTab;
    std::optional<ThemeControl> mTheme;
    std::optional<QMenu> mFiltersMenu;
    std::optional<QMainWindow> mWindow;
    AnchorsDock *mDock = nullptr;
    RowActions *mActions = nullptr;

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
        mTheme.emplace(TestSettings(), TestFolders().themes, QApplication::font());
        mFiltersMenu.emplace();
        mWindow.emplace();
        auto *const filters = new FilterController(&*mFiltersMenu, new QAction(&*mWindow), *mTheme, &*mWindow);
        filters->Bind(&mTab->session);
        mDock = new AnchorsDock(*mTheme, &*mWindow);
        mWindow->addDockWidget(Qt::RightDockWidgetArea, mDock);
        mActions = new RowActions(filters, mDock, *mTheme, &*mWindow);
        mActions->Bind(&mTab->session, &mTab->view);
    }

    void cleanup()
    {
        mWindow.reset();
        mFiltersMenu.reset();
        mTab.reset();
        mTheme.reset();
    }

    void TestShortcutsAnchorAndJump()
    {
        const AnchorManager *const anchors = mTab->session.Anchors();
        Select(0);
        Action(QStringLiteral("Ctrl+1"))->trigger();
        Select(2);
        Action(QStringLiteral("Ctrl+8"))->trigger();
        QCOMPARE(int{anchors->ColorFor(Key(0)).value()}, 0);
        QCOMPARE(int{anchors->ColorFor(Key(2)).value()}, 7);

        Select(0);
        Action(QStringLiteral("F8"))->trigger();
        QCOMPARE(mTab->Table()->currentIndex().row(), 2);
        Action(QStringLiteral("Shift+F8"))->trigger();
        QCOMPARE(mTab->Table()->currentIndex().row(), 0);

        Action(QStringLiteral("Ctrl+9"))->trigger();
        QVERIFY(!anchors->ColorFor(Key(0)).has_value());
        NamedAction("actionClearAllAnchors")->trigger();
        QVERIFY(anchors->Empty());
        // No key does this, because it would be too easy to press.
        QCOMPARE(Action(QStringLiteral("Ctrl+Shift+A")), nullptr);
        QCOMPARE(NamedAction("actionClearAllAnchors")->shortcut(), QKeySequence());
    }

    void TestRemovingCanBeUndone()
    {
        const AnchorManager *const anchors = mTab->session.Anchors();
        QAction *const undo = NamedAction("actionUndoRemoveAnchors");
        QAction *const clear = NamedAction("actionClearAllAnchors");
        QVERIFY(!undo->isEnabled());
        QVERIFY(!clear->isEnabled());
        mTab->Table()->selectAll();
        Action(QStringLiteral("Ctrl+3"))->trigger();
        QVERIFY(mTab->session.Anchors()->SetAnchorNote(Key(1), "a note"));
        QVERIFY(clear->isEnabled());

        Select(1);
        Action(QStringLiteral("Ctrl+9"))->trigger();
        QCOMPARE(anchors->Count(), 2);
        QVERIFY(undo->isEnabled());
        clear->trigger();
        QVERIFY(anchors->Empty());
        QVERIFY(!clear->isEnabled());

        // The last removal is undone first.
        undo->trigger();
        QCOMPARE(anchors->Count(), 2);
        QVERIFY(!anchors->ColorFor(Key(1)).has_value());
        undo->trigger();
        QCOMPARE(anchors->Count(), 3);
        QCOMPARE(int{anchors->ColorFor(Key(1)).value()}, 2);
        QCOMPARE(Note(1), std::string("a note"));
        QVERIFY(!undo->isEnabled());

        // A window without this tab has nothing to undo.
        clear->trigger();
        mActions->Bind(nullptr, nullptr);
        QVERIFY(!undo->isEnabled());
    }

    void TestNoteOfTheCurrentRowIsEdited()
    {
        const QSignalSpy status(&mTab->session, &LogSession::statusMessage);
        QAction *const edit = Action(QStringLiteral("F4"));
        mTab->Table()->setCurrentIndex({});
        edit->trigger();
        QCOMPARE(status.last().first().toString(), QStringLiteral("No row is currently selected."));
        Select(1);
        edit->trigger();
        QCOMPARE(status.last().first().toString(), QStringLiteral("Row is not anchored."));
        QVERIFY(!mTab->session.Anchors()->NoteFor(Key(1)).has_value());

        Action(QStringLiteral("Ctrl+3"))->trigger();
        AnswerNoteDialog(QStringLiteral("  first\tline  "));
        edit->trigger();
        QCOMPARE(Note(1), std::string("first line"));

        AnswerNoteDialog(QStringLiteral("other"), /*accept=*/false);
        edit->trigger();
        QCOMPARE(Note(1), std::string("first line"));

        const qsizetype before = status.count();
        // The letter takes two bytes, so the note is within the limit of the field and over the limit of the anchor.
        AnswerNoteDialog(QString(static_cast<qsizetype>(AnchorManager::MAX_NOTE_BYTES), QChar(u'\u00E9')));
        edit->trigger();
        QCOMPARE(status.count(), before + 1);
        QVERIFY(status.last().first().toString().contains(QStringLiteral("truncated")));
    }

    void TestNoteIsNotLostOnAnotherRow()
    {
        Select(1);
        Action(QStringLiteral("Ctrl+3"))->trigger();
        const QSignalSpy status(&mTab->session, &LogSession::statusMessage);
        QTimer::singleShot(0, this, [this] {
            // A live tail can drop the row while the user types.
            mTab->session.Anchors()->ClearAll();
        });
        AnswerNoteDialog(QStringLiteral("late"));
        Action(QStringLiteral("F4"))->trigger();
        QVERIFY(status.last().first().toString().contains(QStringLiteral("note discarded")));
        QVERIFY(mTab->session.Anchors()->Empty());
    }

    void TestNoteOfALiveTailIsOnlyForThisSession()
    {
        TestTab tail;
        QVERIFY(tail.Follow(LINES));
        mActions->Bind(&tail.session, &tail.view);
        tail.Table()->selectRow(0);
        Action(QStringLiteral("Ctrl+1"))->trigger();
        const QSignalSpy status(&tail.session, &LogSession::statusMessage);
        AnswerNoteDialog(QStringLiteral("seen"));
        Action(QStringLiteral("F4"))->trigger();
        QVERIFY(status.last().first().toString().contains(QStringLiteral("not persisted")));
        QCOMPARE(tail.session.Anchors()->NoteFor(tail.Model()->Anchors().KeyOf(0).value()), std::string("seen"));
        mActions->Bind(nullptr, nullptr);
    }

    void TestF4StaysWithATextField()
    {
        Select(0);
        Action(QStringLiteral("Ctrl+1"))->trigger();
        auto *const field = new QLineEdit(&*mWindow);
        mWindow->setCentralWidget(field);
        mWindow->show();
        QVERIFY(QTest::qWaitForWindowExposed(&*mWindow));
        mWindow->activateWindow();
        QVERIFY(!LeavesF4ToWidget());
        field->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), field);
        QVERIFY(LeavesF4ToWidget());
        // Without the check this would open a dialog and block.
        Action(QStringLiteral("F4"))->trigger();
        QCOMPARE(QApplication::activeModalWidget(), nullptr);

        // In the dock the key edits the note there.
        auto *const inDock = new QLineEdit(mDock);
        mDock->setWidget(inDock);
        inDock->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), inDock);
        QVERIFY(!LeavesF4ToWidget());
    }

    void TestRowMenuShowsTheAnchorOfTheRow()
    {
        QCOMPARE(mActions->CreateRowMenu(-1), nullptr);
        QCOMPARE(mActions->CreateRowMenu(3), nullptr);
        Select(1);
        Action(QStringLiteral("Ctrl+2"))->trigger();

        const std::unique_ptr<QMenu> menu(mActions->CreateRowMenu(1));
        QList<QAction *> entries = menu->actions().last()->menu()->actions();
        entries.removeIf([](const QAction *entry) { return entry->isSeparator(); });
        QCOMPARE(entries.size(), 10);
        QVERIFY(entries[1]->isChecked());
        QVERIFY(!entries[0]->isChecked());
        QVERIFY(entries[8]->isEnabled());
        AnswerNoteDialog(QStringLiteral("from the menu"));
        entries[8]->trigger();
        QCOMPARE(Note(1), std::string("from the menu"));
        entries[9]->trigger();
        QVERIFY(mTab->session.Anchors()->Empty());

        const std::unique_ptr<QMenu> other(mActions->CreateRowMenu(0));
        QVERIFY(!other->actions().last()->menu()->actions().last()->isEnabled());
    }

    void TestAWindowWithoutATabDoesNothing()
    {
        mActions->Bind(nullptr, nullptr);
        Action(QStringLiteral("Ctrl+1"))->trigger();
        Action(QStringLiteral("F8"))->trigger();
        Action(QStringLiteral("F4"))->trigger();
        QCOMPARE(mActions->CreateRowMenu(0), nullptr);
        QVERIFY(mTab->session.Anchors()->Empty());
    }
};

QTEST_MAIN(RowActionsTest)

#include "row_actions_test.moc"
