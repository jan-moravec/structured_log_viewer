/** Tests for the menu of recent sessions. */

#include "apptest_support.hpp"
#include "commands/recent_sessions_menu.hpp"
#include "session/session_database.hpp"
#include "session/session_store.hpp"
#include "test_services.hpp"
#include "test_window.hpp"

#include <QAction>
#include <QDateTime>
#include <QMenu>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <chrono>
#include <memory>
#include <optional>
#include <string>

using namespace logapp;

using namespace apptest_support;

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class RecentSessionsMenuTest : public QObject
{
    Q_OBJECT

private:
    std::optional<QTemporaryDir> mFolder;
    std::unique_ptr<SessionStore> mStore;

    [[nodiscard]] QString Database() const
    {
        return mFolder->filePath(QStringLiteral("sessions-v1.sqlite"));
    }

    /** Puts a session of files or of a live source into the list, and returns its id. */
    [[nodiscard]] QString Add(const std::string &path, bool follow = false, int fileCount = 1) const
    {
        loglib::LogConfiguration configuration;
        configuration.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = decltype(loglib::SourceDescriptor::locators)(
                static_cast<std::size_t>(fileCount), {.path = path, .key = path}
            ),
            .follow = follow,
        };
        return SaveListedSession(*mStore, configuration);
    }

    /** Sets when an entry moved to the top of the list. */
    void SetAge(const QString &id, std::chrono::milliseconds age) const
    {
        static_cast<void>(SessionDatabase(Database())
                              .Run(
                                  QStringLiteral("UPDATE session SET listed_at = ? WHERE id = ?"),
                                  {QDateTime::currentMSecsSinceEpoch() - age.count(), id}
                              ));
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
        mStore = std::make_unique<SessionStore>(TestSettings(), Database());
    }

    void cleanup()
    {
        mStore.reset();
        mFolder.reset();
    }

    void TestAnEmptyMenuSaysWhy()
    {
        QMenu menu;
        const RecentSessionsMenu recent(&menu, *mStore);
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
        SetAge(Add("/logs/a&b", /*follow=*/false, 3), std::chrono::seconds(seconds));
        QMenu menu;
        const RecentSessionsMenu recent(&menu, *mStore);
        emit menu.aboutToShow();
        const QAction *const entry = menu.actions().first();
        // A single ampersand would become the key for the entry.
        QCOMPARE(entry->text(), QStringLiteral("a&&b + 2 more"));
        QCOMPARE(entry->toolTip(), QStringLiteral("/logs/a&b (+ 2 more)\n") + age);
    }

    void TestALiveEntrySaysSo()
    {
        // The first of the list is added last.
        loglib::LogConfiguration stream;
        stream.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::NetworkStream,
            .locators = {{.path = "tcp://0.0.0.0:5514", .key = "tcp://0.0.0.0:5514"}},
        };
        SetAge(SaveListedSession(*mStore, stream), std::chrono::seconds(2));
        // Two tabs followed the same file.
        loglib::LogConfiguration followed;
        followed.source = loglib::SourceDescriptor{
            .kind = loglib::SourceDescriptor::Kind::File,
            .locators = {{.path = "/logs/app.log", .key = "/logs/app.log"}},
            .follow = true,
        };
        SavedSession older;
        QVERIFY(mStore->Save(followed, older, SessionStore::Listing::MoveToTop));
        SetAge(older.Id(), std::chrono::seconds(3));
        SetAge(Add("/logs/app.log", /*follow=*/true), std::chrono::seconds(1));
        QCOMPARE(mStore->Recent().size(), 3);

        QMenu menu;
        const RecentSessionsMenu recent(&menu, *mStore);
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
        SetAge(Add("/logs/one"), std::chrono::seconds(1));
        const QString two = Add("/logs/two");
        SetAge(two, std::chrono::seconds(2));
        QMenu menu;
        const RecentSessionsMenu recent(&menu, *mStore);
        QSignalSpy chosen(&recent, &RecentSessionsMenu::sessionChosen);
        emit menu.aboutToShow();
        // Two entries, a separator and the command to clear them.
        QCOMPARE(menu.actions().size(), 4);
        menu.actions().at(1)->trigger();
        QCOMPARE(chosen.size(), 1);
        QCOMPARE(chosen.first().first().toString(), two);

        menu.actions().last()->trigger();
        QVERIFY(mStore->Recent().isEmpty());
        emit menu.aboutToShow();
        QCOMPARE(menu.actions().size(), 1);
    }
};

QTEST_MAIN(RecentSessionsMenuTest)

#include "recent_sessions_menu_test.moc"
