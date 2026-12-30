/** Tests for the menu of recent sessions. */

#include "apptest_support.hpp"
#include "session/session_history_manager.hpp"
#include "test_services.hpp"
#include "test_window.hpp"
#include "window/recent_sessions_menu.hpp"

#include <QAction>
#include <QDateTime>
#include <QDir>
#include <QMenu>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <chrono>
#include <memory>
#include <optional>
#include <utility>

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class RecentSessionsMenuTest : public QObject
{
    Q_OBJECT

private:
    std::optional<QTemporaryDir> mFolder;
    std::unique_ptr<SessionHistoryManager> mHistory;
    InMemoryRecentsIndexStorage *mStorage = nullptr;

    /** Puts a session with a known age into the list. */
    void Add(const QString &uuid, std::chrono::milliseconds age, int fileCount = 1) const
    {
        QList<RecentSessionEntry> entries = mStorage->Read();
        RecentSessionEntry entry;
        entry.uuid = uuid;
        entry.label = QStringLiteral("a&b");
        entry.primaryLocator = QStringLiteral("/logs/") + uuid;
        entry.fileCount = fileCount;
        entry.timestampMsEpoch = QDateTime::currentMSecsSinceEpoch() - age.count();
        entries.append(entry);
        mStorage->Write(entries);
    }

private slots:
    static void initTestCase()
    {
        UseTestProfile();
    }

    void init()
    {
        ResetServices();
        mFolder.emplace();
        auto storage = std::make_unique<InMemoryRecentsIndexStorage>();
        mStorage = storage.get();
        mHistory = std::make_unique<SessionHistoryManager>(TestSettings(), QDir(mFolder->path()), std::move(storage));
    }

    void cleanup()
    {
        mHistory.reset();
        mFolder.reset();
    }

    void TestAnEmptyMenuSaysWhy()
    {
        QMenu without;
        const RecentSessionsMenu noHistory(&without, nullptr);
        emit without.aboutToShow();
        QCOMPARE(without.actions().size(), 1);
        QVERIFY(!without.actions().first()->isEnabled());

        QMenu menu;
        const RecentSessionsMenu recent(&menu, mHistory.get());
        emit menu.aboutToShow();
        QCOMPARE(menu.actions().size(), 1);
        QCOMPARE(menu.actions().first()->text(), QStringLiteral("(no recent sessions)"));
        QVERIFY(!menu.actions().first()->isEnabled());
    }

    void TestAnEntryNamesItsSourceAndAge_data()
    {
        QTest::addColumn<qint64>("seconds");
        QTest::addColumn<QString>("age");
        QTest::newRow("future") << qint64{-500} << QStringLiteral("just now");
        QTest::newRow("seconds") << qint64{20} << QStringLiteral("just now");
        QTest::newRow("minute") << qint64{70} << QStringLiteral("1 minute ago");
        QTest::newRow("minutes") << qint64{130} << QStringLiteral("2 minutes ago");
        QTest::newRow("hour") << qint64{3700} << QStringLiteral("1 hour ago");
        QTest::newRow("hours") << qint64{(5 * 3600) + 60} << QStringLiteral("5 hours ago");
        QTest::newRow("day") << qint64{25 * 3600} << QStringLiteral("1 day ago");
        QTest::newRow("days") << qint64{73 * 3600} << QStringLiteral("3 days ago");
        const qint64 longAgo = qint64{40} * 24 * 3600;
        QTest::newRow("date") << longAgo
                              << QDateTime::currentDateTime().addSecs(-longAgo).toString(QStringLiteral("yyyy-MM-dd"));
    }

    void TestAnEntryNamesItsSourceAndAge()
    {
        QFETCH(const qint64, seconds);
        QFETCH(const QString, age);
        Add(QStringLiteral("one"), std::chrono::seconds(seconds), 3);
        QMenu menu;
        const RecentSessionsMenu recent(&menu, mHistory.get());
        emit menu.aboutToShow();
        const QAction *const entry = menu.actions().first();
        // A single ampersand would become the key for the entry.
        QCOMPARE(entry->text(), QStringLiteral("a&&b"));
        QCOMPARE(entry->toolTip(), QStringLiteral("/logs/one (+ 2 more)\n") + age);
    }

    void TestALiveEntrySaysSo()
    {
        RecentSessionEntry entry;
        entry.uuid = QStringLiteral("tail");
        entry.label = QStringLiteral("app.log");
        entry.primaryLocator = QStringLiteral("/logs/app.log");
        entry.kind = RecentSessionEntry::Kind::FollowedFile;
        entry.liveKey = QStringLiteral("file");
        RecentSessionEntry stream = entry;
        stream.uuid = QStringLiteral("stream");
        stream.label = QStringLiteral("tcp://0.0.0.0:5514");
        stream.primaryLocator = stream.label;
        stream.kind = RecentSessionEntry::Kind::NetworkStream;
        stream.liveKey = QStringLiteral("tcp");
        // Two tabs followed the same file.
        RecentSessionEntry older = entry;
        older.uuid = QStringLiteral("older");
        mStorage->Write({entry, stream, older});

        QMenu menu;
        const RecentSessionsMenu recent(&menu, mHistory.get());
        emit menu.aboutToShow();
        // Two entries, a separator and the command to clear them.
        QCOMPARE(menu.actions().size(), 4);
        QCOMPARE(menu.actions().at(0)->text(), QStringLiteral("app.log (live)"));
        QCOMPARE(menu.actions().at(1)->text(), QStringLiteral("TCP 0.0.0.0:5514 (live)"));
        QVERIFY(menu.actions().at(0)->toolTip().startsWith(QStringLiteral("/logs/app.log\n")));
        QVERIFY(menu.actions().at(1)->toolTip().contains(QStringLiteral("Export Session Bundle")));
    }

    void TestChoosingAndClearing()
    {
        Add(QStringLiteral("one"), std::chrono::seconds(1));
        Add(QStringLiteral("two"), std::chrono::seconds(2));
        QMenu menu;
        const RecentSessionsMenu recent(&menu, mHistory.get());
        QSignalSpy chosen(&recent, &RecentSessionsMenu::sessionChosen);
        const QSignalSpy cleared(&recent, &RecentSessionsMenu::cleared);
        emit menu.aboutToShow();
        // Two entries, a separator and the command to clear them.
        QCOMPARE(menu.actions().size(), 4);
        menu.actions().at(1)->trigger();
        QCOMPARE(chosen.size(), 1);
        QCOMPARE(chosen.first().first().toString(), QStringLiteral("two"));

        menu.actions().last()->trigger();
        QCOMPARE(cleared.size(), 1);
        emit menu.aboutToShow();
        QCOMPARE(menu.actions().size(), 1);
    }
};

QTEST_MAIN(RecentSessionsMenuTest)

#include "recent_sessions_menu_test.moc"
