/** Tests for using a main window with the keyboard. They send real keys to a window that is shown. */

#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "test_window.hpp"
#include "views/find_bar.hpp"
#include "views/find_record_widget.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "window/session_tabs.hpp"

#include <QApplication>
#include <QByteArray>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPoint>
#include <QSettings>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>

#include <optional>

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
        QSettings().clear();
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
        QCOMPARE(bar->width(), mWindow->activeSessionView()->width());

        // All tabs share the bar.
        mWindow->Trigger("actionNewTab");
        QVERIFY(bar->isVisible());
        QTRY_COMPARE(top(mWindow->activeSessionView()), top(bar) + bar->height());
        mWindow->Trigger("actionPreviousTab");

        SearchField()->setFocus();
        Press(Qt::Key_Escape);
        QVERIFY(!bar->isVisible());
        QVERIFY(Table()->hasFocus());
        QTRY_COMPARE(top(Table()), tableTop);
        QCOMPARE(Table()->height(), tableHeight);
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
        QVERIFY(!SearchField()->isVisible());
        QVERIFY(Table()->hasFocus());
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
        QTRY_COMPARE(ResultText(), QStringLiteral("2 matches"));

        mWindow->Trigger("actionNewTab");
        QVERIFY(Open(LINES, QStringLiteral("b.jsonl")));
        QVERIFY(SearchField()->text().isEmpty());
        QVERIFY(ResultText().isEmpty());
        SearchField()->setFocus();
        Type(QStringLiteral("not there"));
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));

        mWindow->Trigger("actionPreviousTab");
        QCOMPARE(SearchField()->text(), QStringLiteral("error"));
        QTRY_COMPARE(ResultText(), QStringLiteral("2 matches"));
        mWindow->Trigger("actionNextTab");
        QCOMPARE(SearchField()->text(), QStringLiteral("not there"));
        QTRY_COMPARE(ResultText(), QStringLiteral("No matches"));
    }
};

QTEST_MAIN(WindowKeyboardTest)
#include "window_keyboard_test.moc"
