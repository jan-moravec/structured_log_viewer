/** Tests for the two actions about rotated logs. */

#include "commands/rotation_actions.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "test_services.hpp"
#include "test_session_tabs.hpp"

#include <QAction>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <optional>

using namespace logapp;

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class RotationActionsTest : public QObject
{
    Q_OBJECT

private:
    std::optional<TestSessionTabs> mTest;
    QAction *mAdd = nullptr;
    QAction *mUndo = nullptr;
    RotationActions *mActions = nullptr;

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        TestPrompts().Clear();
        TestSettings().SetAutoDetectRotatedHistory(true);
        mTest.emplace();
        mAdd = new QAction(&mTest->window);
        mAdd->setCheckable(true);
        mUndo = new QAction(&mTest->window);
        mActions = new RotationActions(mAdd, mUndo, TestSettings(), mTest->archive, &mTest->window);
        mActions->Bind(mTest->tabs->ActiveSession());
    }

    void cleanup()
    {
        mTest.reset();
    }

    void TestTheActionFollowsThePreferenceAndTheLaunchOption()
    {
        LogSession *const session = mTest->tabs->ActiveSession();
        QVERIFY(mAdd->isChecked());

        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("app.log"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{\"n\":1}\n");
        file.close();
        session->Loader()->OpenFiles({path}, SessionLoader::RotatedHistory::Off);
        QTRY_VERIFY_WITH_TIMEOUT(!session->Source().IsActive() && session->Model()->rowCount() == 1, 60000);
        QVERIFY(!mAdd->isChecked());
        // The preference is on all the time, and choosing it again still ends the exception.
        mAdd->trigger();
        QVERIFY(mAdd->isChecked());
        QVERIFY(session->Source().Descriptor()->followRotationSiblings);
        mAdd->trigger();
        QVERIFY(!mAdd->isChecked());
        QVERIFY(!TestSettings().AutoDetectRotatedHistory());
    }

    void TestUndoLeavesTheChosenFile()
    {
        LogSession *const session = mTest->tabs->ActiveSession();
        const QString log = mTest->WriteLog(QStringLiteral("app.log"), 3);
        QVERIFY(!mTest->WriteLog(QStringLiteral("app.log.1"), 5).isEmpty());
        QVERIFY(!mUndo->isEnabled());
        session->Loader()->OpenFiles({log});
        QVERIFY(TestSessionTabs::WaitForRows(session, 8));
        QVERIFY(mUndo->isEnabled());
        mUndo->trigger();
        QVERIFY(TestSessionTabs::WaitForRows(session, 3));
        QVERIFY(!mUndo->isEnabled());
    }

    void TestUndoKeepsTheEntryOfALiveTail()
    {
        LogSession *const session = mTest->tabs->ActiveSession();
        const QString log = mTest->WriteLog(QStringLiteral("app.log"), 3);
        QVERIFY(!mTest->WriteLog(QStringLiteral("app.log.1"), 5).isEmpty());
        session->Loader()->OpenLiveTail(log);
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 8, TestSessionTabs::TIMEOUT_MS);
        mUndo->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 3, TestSessionTabs::TIMEOUT_MS);
        QVERIFY(session->Source().IsLive());
        QCOMPARE(mTest->sessions.Recent().size(), 1);
        QCOMPARE(mTest->sessions.Recent().front().kind, RecentSession::Kind::FollowedFile);
        const QString uuid = mTest->sessions.Recent().front().id;

        // The entry also stays the same when the tab leaves the tail while its rotated files still load.
        session->Loader()->OpenLiveTail(log);
        session->Loader()->OpenLiveTail(mTest->WriteLog(QStringLiteral("other.log"), 2));
        QTRY_COMPARE_WITH_TIMEOUT(session->Model()->rowCount(), 2, TestSessionTabs::TIMEOUT_MS);
        QCOMPARE(mTest->sessions.Recent().size(), 2);
        QCOMPARE(mTest->sessions.Recent().back().id, uuid);
    }
};

QTEST_MAIN(RotationActionsTest)

#include "rotation_actions_test.moc"
