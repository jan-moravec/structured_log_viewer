/** Tests for the actions that pause, follow and stop the live tail of the selected tab. */

#include "models/qt_streaming_log_sink.hpp"
#include "test_tab.hpp"
#include "window/stream_controls.hpp"
#include "window/themed_icons.hpp"

#include <QAction>
#include <QMainWindow>
#include <QSignalSpy>
#include <QTest>
#include <QToolBar>

#include <optional>

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class StreamControlsTest : public QObject
{
    Q_OBJECT

private:
    // The tabs come before the window, because the controls must be gone before they are.
    std::optional<TestTab> mFirst;
    std::optional<TestTab> mSecond;
    std::optional<QMainWindow> mWindow;
    StreamControls::Actions mActions;
    StreamControls *mControls = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        mFirst.emplace();
        mSecond.emplace();
        mWindow.emplace();
        const auto addAction = [this](bool checkable) {
            auto *action = new QAction(&*mWindow);
            action->setCheckable(checkable);
            return action;
        };
        mActions = {.pause = addAction(true), .follow = addAction(true), .stop = addAction(false)};
        auto *icons = new ThemedIcons(&*mWindow);
        mControls = new StreamControls(mActions, *icons, &*mWindow);
        mControls->Bind(&mFirst->session, &mFirst->view);
        icons->Refresh();
    }

    void cleanup()
    {
        mWindow.reset();
        mSecond.reset();
        mFirst.reset();
    }

    void TestTheControlsAreOnlyThereForALiveTail()
    {
        QVERIFY(mControls->Toolbar()->isHidden());
        QVERIFY(!mActions.pause->isEnabled());
        QVERIFY(!mActions.follow->isEnabled());
        QVERIFY(!mActions.stop->isEnabled());

        QVERIFY(mFirst->Follow("{\"n\":1}\n"));
        QVERIFY(!mControls->Toolbar()->isHidden());
        QVERIFY(mActions.stop->isEnabled());

        mActions.stop->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(!mFirst->session.IsSessionActive(), TestTab::TIMEOUT_MS);
        QVERIFY(mControls->Toolbar()->isHidden());
        QVERIFY(!mActions.stop->isEnabled());
    }

    void TestEachTabKeepsItsOwnState()
    {
        QVERIFY(mFirst->Follow("{\"n\":1}\n"));
        QVERIFY(mSecond->Follow("{\"n\":1}\n"));
        mActions.pause->setChecked(true);
        mActions.follow->setChecked(false);
        QVERIFY(mFirst->Model()->Sink()->IsPaused());
        QVERIFY(!mFirst->session.FollowsNewest());

        mControls->Bind(&mSecond->session, &mSecond->view);
        QVERIFY(!mActions.pause->isChecked());
        QVERIFY(mActions.follow->isChecked());
        QVERIFY(!mSecond->Model()->Sink()->IsPaused());
        QVERIFY(mFirst->Model()->Sink()->IsPaused());

        mControls->Bind(&mFirst->session, &mFirst->view);
        QVERIFY(mActions.pause->isChecked());
        QVERIFY(!mActions.follow->isChecked());
    }

    void TestScrollingInTheTableStartsAndStopsToFollow()
    {
        QVERIFY(mFirst->Follow("{\"n\":1}\n"));
        QVERIFY(mActions.follow->isChecked());
        emit mFirst->Table()->userScrolledAwayFromTail();
        QVERIFY(!mActions.follow->isChecked());
        emit mFirst->Table()->userScrolledToTail();
        QVERIFY(mActions.follow->isChecked());

        // The table of a hidden tab has no influence.
        mControls->Bind(&mSecond->session, &mSecond->view);
        QVERIFY(mActions.follow->isChecked());
        emit mFirst->Table()->userScrolledAwayFromTail();
        QVERIFY(mActions.follow->isChecked());
    }

    void TestItTicksDuringALiveTail()
    {
        const QSignalSpy ticks(mControls, &StreamControls::ticked);
        QVERIFY(mFirst->Follow("{\"n\":1}\n"));
        QTRY_VERIFY_WITH_TIMEOUT(ticks.count() > 0, TestTab::TIMEOUT_MS);
    }
};

QTEST_MAIN(StreamControlsTest)
#include "stream_controls_test.moc"
