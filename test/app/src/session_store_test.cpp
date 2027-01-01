#include "session/session_database.hpp"
#include "session/session_store.hpp"
#include "settings/app_settings.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QCoreApplication>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <cstdlib>
#include <memory>
#include <optional>
#include <string>

using namespace logapp;

namespace
{

/** The argument with which this program writes to a database and ends before the change is committed. */
constexpr auto DIE_WHILE_SAVING = "--die-while-saving";

[[nodiscard]] loglib::LogConfiguration FileSession(const std::string &path, bool follow = false)
{
    loglib::LogConfiguration configuration;
    configuration.source = loglib::SourceDescriptor{
        .kind = loglib::SourceDescriptor::Kind::File,
        .locators = {{.path = path, .key = path}},
        .follow = follow,
    };
    return configuration;
}

/** The path of the first file of a saved session, or an empty text if there is no such session. */
[[nodiscard]] QString SourceOf(SessionStore &store, const QString &id)
{
    const std::optional<SessionStore::Opened> opened = store.Open(id);
    if (!opened.has_value() || !opened->configuration.source.has_value())
    {
        return {};
    }
    return QString::fromStdString(opened->configuration.source->locators.front().path);
}

/** Saves a session that no tab has afterwards, and returns its id. */
[[nodiscard]] QString Listed(SessionStore &store, const std::string &path)
{
    SavedSession handle;
    return store.Save(FileSession(path), handle, SessionStore::Listing::MoveToTop) ? handle.Id() : QString();
}

[[nodiscard]] QStringList ListedIds(const SessionStore &store)
{
    QStringList ids;
    for (const RecentSession &entry : store.Recent())
    {
        ids.append(entry.id);
    }
    return ids;
}

[[nodiscard]] SavedWindow WindowWith(const QStringList &sessions)
{
    SavedWindow window{.geometry = "geometry", .dockState = "docks", .tabs = {}, .activeTab = 0};
    for (const QString &id : sessions)
    {
        window.tabs.push_back({.session = id, .title = QStringLiteral("title"), .customTitle = {}});
    }
    return window;
}

[[nodiscard]] int CountSessions(const QString &database)
{
    QSqlQuery query = SessionDatabase(database).Run(QStringLiteral("SELECT COUNT(*) FROM session"));
    return query.next() ? query.value(0).toInt() : -1;
}

[[nodiscard]] QByteArray ContentOf(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): a QtTest fixture, which moc expects to look like this.
class SessionStoreTest : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> mFolder;
    std::unique_ptr<QSettings> mFile;
    std::unique_ptr<AppSettings> mSettings;

    [[nodiscard]] QString Database() const
    {
        return mFolder->filePath(QStringLiteral("sessions-v1.sqlite"));
    }

    [[nodiscard]] std::unique_ptr<SessionStore> Store() const
    {
        return std::make_unique<SessionStore>(*mSettings, Database());
    }

private slots:
    void init()
    {
        mFolder = std::make_unique<QTemporaryDir>();
        QVERIFY(mFolder->isValid());
        mFile = std::make_unique<QSettings>(mFolder->filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
        mSettings = std::make_unique<AppSettings>(*mFile);
    }

    void cleanup()
    {
        mSettings.reset();
        mFile.reset();
        mFolder.reset();
    }

    void TestANewDatabaseGetsItsTables()
    {
        const auto store = Store();

        QVERIFY(store->IsAvailable());
        QVERIFY(store->DamagedDatabase().isEmpty());
        QCOMPARE(store->DatabasePath(), Database());
        QVERIFY(store->Recent().isEmpty());
        QCOMPARE(CountSessions(Database()), 0);
    }

    void TestAFileThatIsNoDatabaseStaysAsItIs()
    {
        const QByteArray content("This is not a database, but the user may want it back.\n");
        {
            QFile file(Database());
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(content);
        }

        const auto store = Store();

        QVERIFY(store->IsAvailable());
        QCOMPARE(store->DamagedDatabase(), Database());
        QCOMPARE(store->DatabasePath(), mFolder->filePath(QStringLiteral("sessions-v1-2.sqlite")));
        QCOMPARE(ContentOf(Database()), content);
        QVERIFY(!Listed(*store, "/logs/a.json").isEmpty());

        // The next start takes the newer file and has nothing to report.
        const auto next = Store();
        QCOMPARE(next->DatabasePath(), store->DatabasePath());
        QVERIFY(next->DamagedDatabase().isEmpty());
        QCOMPARE(next->Recent().size(), 1);
    }

    void TestADamagedDatabaseStaysAsItIs()
    {
        {
            const auto store = Store();
            for (int i = 0; i < 20; ++i)
            {
                QVERIFY(!Listed(*store, "/logs/" + std::to_string(i) + ".json").isEmpty());
            }
        }
        // Overwrites a page behind the first one, which holds the list of the tables.
        {
            QFile file(Database());
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.size() > 8192);
            QVERIFY(file.seek(4096));
            file.write(QByteArray(4096, '\x5a'));
        }
        const QByteArray content = ContentOf(Database());

        const auto store = Store();

        QCOMPARE(store->DamagedDatabase(), Database());
        QVERIFY(store->Recent().isEmpty());
        QCOMPARE(ContentOf(Database()), content);
    }

    void TestAHeldDatabaseIsNotDamaged()
    {
        QString id;
        {
            const auto store = Store();
            id = Listed(*store, "/logs/a.json");
        }
        const SessionDatabase other(Database());
        static_cast<void>(other.Run(QStringLiteral("BEGIN EXCLUSIVE")));

        const auto store = Store();

        QVERIFY(store->IsAvailable());
        QVERIFY(store->DamagedDatabase().isEmpty());
        QCOMPARE(store->DatabasePath(), Database());
        static_cast<void>(other.Run(QStringLiteral("COMMIT")));
        QCOMPARE(ListedIds(*store), QStringList{id});
    }

    void TestAReadOnlyPlaceCanOnlyBeRead_data()
    {
        QTest::addColumn<bool>("isFolder");
        QTest::newRow("file") << false;
        QTest::newRow("folder") << true;
    }

    void TestAReadOnlyPlaceCanOnlyBeRead()
    {
        QFETCH(const bool, isFolder);
        const QString id = Listed(*Store(), "/logs/a.json");
        const QString place = isFolder ? mFolder->path() : Database();
        const QFile::Permissions before = QFile::permissions(place);
        const auto restore = qScopeGuard([&] { QFile::setPermissions(place, before); });
        QVERIFY(QFile::setPermissions(place, QFile::ReadOwner | (isFolder ? QFile::ExeOwner : QFile::Permissions())));
        if (QFile probe(isFolder ? mFolder->filePath(QStringLiteral("probe")) : Database());
            probe.open(QIODevice::Append))
        {
            QSKIP("This system or user can write anyway.");
        }

        const auto store = Store();

        QVERIFY(!store->IsAvailable());
        QVERIFY(store->DamagedDatabase().isEmpty());
        QCOMPARE(ListedIds(*store), QStringList{id});
    }

    void TestAProgramThatEndsWhileSavingLeavesTheLastCompleteState()
    {
        QString id;
        {
            const auto store = Store();
            id = Listed(*store, "/logs/a.json");
        }

        QProcess process;
        process.start(QCoreApplication::applicationFilePath(), {QLatin1String(DIE_WHILE_SAVING), Database()});
        QVERIFY(process.waitForFinished());
        QCOMPARE(process.exitCode(), 3);

        const auto store = Store();
        QVERIFY(store->DamagedDatabase().isEmpty());
        QCOMPARE(ListedIds(*store), QStringList{id});
        QCOMPARE(SourceOf(*store, id), QStringLiteral("/logs/a.json"));
    }

    void TestTheListKeepsAsManyAsThePreferenceAllows()
    {
        mSettings->SetMaxRecentSessions(2);
        const auto store = Store();

        const QString first = Listed(*store, "/logs/1.json");
        const QString second = Listed(*store, "/logs/2.json");
        const QString third = Listed(*store, "/logs/3.json");

        QCOMPARE(ListedIds(*store), (QStringList{third, second}));
        QCOMPARE(CountSessions(Database()), 2);
        QVERIFY(!store->Has(first));
    }

    void TestASessionOfAWindowOrAnOpenTabStaysBeyondTheLimit()
    {
        mSettings->SetMaxRecentSessions(1);
        const auto store = Store();
        SavedSession inTab;
        QVERIFY(store->Save(FileSession("/logs/tab.json"), inTab, SessionStore::Listing::MoveToTop));
        const QString inWindow = Listed(*store, "/logs/window.json");
        QVERIFY(store->SaveWindows({WindowWith({inWindow})}));

        const QString newest = Listed(*store, "/logs/newest.json");

        QCOMPARE(ListedIds(*store), QStringList{newest});
        QVERIFY(store->Has(inTab.Id()));
        QVERIFY(store->Has(inWindow));

        // Without their last use, they go.
        const QString tab = inTab.Id();
        inTab = {};
        QVERIFY(store->SaveWindows({}));
        QVERIFY(!store->Has(tab));
        QVERIFY(!store->Has(inWindow));
    }

    void TestRemovingAndClearingOnlyTakeFromTheList()
    {
        const auto store = Store();
        const QString inWindow = Listed(*store, "/logs/window.json");
        const QString other = Listed(*store, "/logs/other.json");
        QVERIFY(store->SaveWindows({WindowWith({inWindow})}));
        QSignalSpy changed(store.get(), &SessionStore::recentChanged);

        store->Remove(inWindow);

        QCOMPARE(changed.count(), 1);
        QCOMPARE(ListedIds(*store), QStringList{other});
        QVERIFY(store->Has(inWindow));

        store->ClearRecent();

        QVERIFY(store->Recent().isEmpty());
        QVERIFY(store->Has(inWindow));
        QVERIFY(!store->Has(other));
    }

    void TestAClearedSessionCannotBeReadInTheFile()
    {
        const auto store = Store();
        static_cast<void>(Listed(*store, "/logs/private.json"));
        QVERIFY(ContentOf(Database()).contains("private.json"));

        store->ClearRecent();

        QVERIFY(!ContentOf(Database()).contains("private.json"));
    }

    void TestAnOpenedSourceIsNotKeptBeyondTheLimit()
    {
        mSettings->SetMaxRecentSessions(1);
        const auto store = Store();
        SavedSession first;
        QVERIFY(store->Save(FileSession("/logs/live.json", /*follow=*/true), first, SessionStore::Listing::MoveToTop));
        const QString id = first.Id();
        first = {};
        store->Keep(id);

        // The user follows the file again, which takes over its entry.
        SavedSession second;
        QVERIFY(store->Save(FileSession("/logs/live.json", /*follow=*/true), second, SessionStore::Listing::MoveToTop));
        QCOMPARE(second.Id(), id);

        const QString newest = Listed(*store, "/logs/newest.json");
        QCOMPARE(ListedIds(*store), QStringList{newest});
    }

    void TestASecondTabCannotTakeTheSameSession()
    {
        const auto store = Store();
        const QString id = Listed(*store, "/logs/a.json");

        std::optional<SessionStore::Opened> first = store->Open(id);
        QVERIFY(first.has_value());
        QCOMPARE(first->handle.Id(), id);
        std::optional<SessionStore::Opened> second = store->Open(id);
        QVERIFY(second.has_value());
        QVERIFY(second->handle.IsEmpty());

        // The second tab gets an entry of its own when it is saved.
        QVERIFY(store->Save(second->configuration, second->handle, SessionStore::Listing::MoveToTop));
        QVERIFY(second->handle.Id() != id);
        QCOMPARE(store->Recent().size(), 2);

        first.reset();
        const std::optional<SessionStore::Opened> third = store->Open(id);
        QVERIFY(third.has_value());
        QCOMPARE(third->handle.Id(), id);
    }

    void TestAFollowedFileHasOneEntry()
    {
        const auto store = Store();
        SavedSession first;
        QVERIFY(store->Save(FileSession("/logs/a.log", /*follow=*/true), first, SessionStore::Listing::MoveToTop));
        const QString id = first.Id();

        // While a tab has the entry, another one gets its own.
        SavedSession second;
        QVERIFY(store->Save(FileSession("/logs/a.log", /*follow=*/true), second, SessionStore::Listing::MoveToTop));
        QVERIFY(second.Id() != id);

        first = {};
        second = {};
        SavedSession third;
        QVERIFY(store->Save(FileSession("/logs/a.log", /*follow=*/true), third, SessionStore::Listing::MoveToTop));
        QCOMPARE(store->Recent().size(), 2);
        QCOMPARE(store->Recent().front().kind, RecentSession::Kind::FollowedFile);
    }

    void TestSavingWithoutMovingKeepsTheOrder()
    {
        const auto store = Store();
        SavedSession older;
        QVERIFY(store->Save(FileSession("/logs/older.json"), older, SessionStore::Listing::MoveToTop));
        const QString newer = Listed(*store, "/logs/newer.json");

        QVERIFY(store->Save(FileSession("/logs/changed.json"), older, SessionStore::Listing::Unchanged));

        QCOMPARE(ListedIds(*store), (QStringList{newer, older.Id()}));
        QCOMPARE(store->Recent().back().path, QStringLiteral("/logs/changed.json"));

        // A session that was never listed stays off the list.
        SavedSession unlisted;
        QVERIFY(store->Save(FileSession("/logs/unlisted.json"), unlisted, SessionStore::Listing::Unchanged));
        QCOMPARE(store->Recent().size(), 2);
        QVERIFY(store->Has(unlisted.Id()));
    }

    void TestTwoProgramsDoNotLoseEachOthersChanges()
    {
        const auto first = Store();
        const auto second = Store();

        const QString a = Listed(*first, "/logs/a.json");
        const QString b = Listed(*second, "/logs/b.json");
        SavedSession open;
        QVERIFY(first->Save(FileSession("/logs/open.json"), open, SessionStore::Listing::MoveToTop));

        QCOMPARE(ListedIds(*first), (QStringList{open.Id(), b, a}));
        QCOMPARE(ListedIds(*second), ListedIds(*first));

        // The other program does not know that a tab has the session, so the next save writes it again.
        second->ClearRecent();
        QVERIFY(!first->Has(open.Id()));
        QVERIFY(first->Save(FileSession("/logs/open.json"), open, SessionStore::Listing::Unchanged));
        QVERIFY(first->Has(open.Id()));
    }

    void TestWhileAnotherProgramWritesNothingIsLost()
    {
        const auto store = Store();
        const QString id = Listed(*store, "/logs/a.json");
        QVERIFY(store->SaveWindows({WindowWith({id})}));

        {
            const SessionDatabase other(Database());
            static_cast<void>(other.Run(QStringLiteral("BEGIN IMMEDIATE")));
            SavedSession handle;
            QVERIFY(!store->Save(FileSession("/logs/b.json"), handle, SessionStore::Listing::MoveToTop));
            QVERIFY(handle.IsEmpty() || !store->Has(handle.Id()));

            // Reading works, so the windows come back without the protection.
            const std::optional<SessionStore::Restore> restore = store->StartRestore();
            QVERIFY(restore.has_value());
            QCOMPARE(restore->windows.size(), std::size_t{1});
            static_cast<void>(other.Run(QStringLiteral("COMMIT")));
        }

        QVERIFY(!Listed(*store, "/logs/b.json").isEmpty());
        QCOMPARE(store->Recent().size(), 2);
    }

    void TestAFailedStepLeavesTheOldState()
    {
        const auto store = Store();
        SavedSession handle;
        QVERIFY(store->Save(FileSession("/logs/a.json"), handle, SessionStore::Listing::MoveToTop));
        QVERIFY(store->SaveWindows({WindowWith({handle.Id()})}));
        // Refuses the windows, after the session of the same step was written.
        static_cast<void>(SessionDatabase(Database())
                              .Run(QStringLiteral(
                                  "CREATE TRIGGER refuse BEFORE INSERT ON window"
                                  " BEGIN SELECT RAISE(ABORT, 'refused'); END"
                              )));

        const bool done = store->InOneStep([&] {
            return store->Save(FileSession("/logs/changed.json"), handle, SessionStore::Listing::Unchanged) &&
                   store->SaveWindows({WindowWith({}), WindowWith({})});
        });

        QVERIFY(!done);
        QCOMPARE(SourceOf(*store, handle.Id()), QStringLiteral("/logs/a.json"));
        const std::optional<SessionStore::Restore> restore = store->StartRestore();
        QVERIFY(restore.has_value());
        QCOMPARE(restore->windows.size(), std::size_t{1});
        QCOMPARE(restore->windows.front().tabs.size(), std::size_t{1});
    }

    void TestTheWindowsComeBackAsTheyWereSaved()
    {
        const auto store = Store();
        const QString id = Listed(*store, "/logs/a.json");
        SavedWindow window = WindowWith({id, QString()});
        window.tabs.back() = {.session = {}, .title = QStringLiteral("stdin"), .customTitle = QStringLiteral("mine")};
        window.activeTab = 1;
        QVERIFY(store->SaveWindows({window, WindowWith({QStringLiteral("gone")})}));

        const std::optional<SessionStore::Restore> restore = store->StartRestore();

        QVERIFY(restore.has_value());
        QVERIFY(!restore->lastRestoreFailed);
        QCOMPARE(restore->windows.size(), std::size_t{2});
        const SavedWindow &first = restore->windows.front();
        QCOMPARE(first.geometry, QByteArray("geometry"));
        QCOMPARE(first.dockState, QByteArray("docks"));
        QCOMPARE(first.activeTab, 1);
        QCOMPARE(first.tabs.size(), std::size_t{2});
        QCOMPARE(first.tabs[0].session, id);
        QVERIFY(first.tabs[1].session.isEmpty());
        QCOMPARE(first.tabs[1].title, QStringLiteral("stdin"));
        QCOMPARE(first.tabs[1].customTitle, QStringLiteral("mine"));
        // A tab whose session is gone is saved without one.
        QVERIFY(restore->windows.back().tabs.front().session.isEmpty());
        QVERIFY(store->FinishRestore());
    }

    void TestAnUnfinishedRestoreGivesNoWindowsButKeepsTheirSessions()
    {
        mSettings->SetMaxRecentSessions(1);
        QStringList ids;
        {
            const auto store = Store();
            // Five sessions of one window, which only the window keeps.
            QList<SavedSession *> handles;
            std::vector<std::unique_ptr<SavedSession>> tabs;
            for (int i = 0; i < 5; ++i)
            {
                tabs.push_back(std::make_unique<SavedSession>());
                QVERIFY(store->Save(
                    FileSession("/logs/" + std::to_string(i) + ".json"), *tabs.back(), SessionStore::Listing::Unchanged
                ));
                ids.append(tabs.back()->Id());
            }
            QVERIFY(store->SaveWindows({WindowWith(ids)}));
            QVERIFY(store->StartRestore().has_value());
            QVERIFY(store->Recent().isEmpty());
        }

        const auto store = Store();
        const std::optional<SessionStore::Restore> restore = store->StartRestore();

        QVERIFY(restore.has_value());
        QVERIFY(restore->lastRestoreFailed);
        QVERIFY(restore->windows.empty());
        QCOMPARE(ListedIds(*store), ids);

        // They push nothing else off, and stay when something else is added.
        QVERIFY(store->SaveWindows({}));
        const QString newest = Listed(*store, "/logs/newest.json");
        QCOMPARE(ListedIds(*store), QStringList{newest} + ids);

        // Once opened, an entry counts like any other.
        QVERIFY(store->Open(ids.back()).has_value());
        QVERIFY(!Listed(*store, "/logs/after.json").isEmpty());
        QVERIFY(!ListedIds(*store).contains(ids.back()));
        QVERIFY(ListedIds(*store).contains(ids.front()));

        // The next restore works again.
        const std::optional<SessionStore::Restore> next = store->StartRestore();
        QVERIFY(next.has_value());
        QVERIFY(!next->lastRestoreFailed);
    }

    void TestDroppedWindowsLeaveTheirSessionsInTheList()
    {
        mSettings->SetMaxRecentSessions(1);
        const auto store = Store();
        QStringList ids;
        std::vector<std::unique_ptr<SavedSession>> tabs;
        for (int i = 0; i < 3; ++i)
        {
            tabs.push_back(std::make_unique<SavedSession>());
            QVERIFY(store->Save(
                FileSession("/logs/" + std::to_string(i) + ".json"), *tabs.back(), SessionStore::Listing::Unchanged
            ));
            ids.append(tabs.back()->Id());
        }
        QVERIFY(store->SaveWindows({WindowWith(ids)}));
        tabs.clear();

        QVERIFY(store->DropWindows());

        QCOMPARE(ListedIds(*store), ids);
        const std::optional<SessionStore::Restore> restore = store->StartRestore();
        QVERIFY(restore.has_value());
        QVERIFY(restore->windows.empty());
        QVERIFY(!restore->lastRestoreFailed);
    }

    void TestOpeningASessionThatIsNotThereGivesNothing()
    {
        const auto store = Store();

        QVERIFY(!store->Open(QStringLiteral("nothing")).has_value());
    }
};

int main(int argc, char *argv[])
{
    QCoreApplication application(argc, argv);
    const QStringList arguments = QCoreApplication::arguments();
    if (arguments.size() == 3 && arguments[1] == QLatin1String(DIE_WHILE_SAVING))
    {
        SessionDatabase database(arguments[2]);
        static_cast<void>(database.Transaction(SessionDatabase::LONG_WAIT, [&database] {
            static_cast<void>(database.Run(QStringLiteral("DELETE FROM session")));
            // Enough to make SQLite write to the file before the commit.
            for (int i = 0; i < 5000; ++i)
            {
                static_cast<void>(database.Run(
                    QStringLiteral(
                        "INSERT INTO session (id, configuration, label, path, file_count, kind)"
                        " VALUES (?, ?, '', '', 0, 'files')"
                    ),
                    {i, QString(1000, QLatin1Char('x'))}
                ));
            }
            std::_Exit(3);
            return true;
        }));
        return 1;
    }
    SessionStoreTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "session_store_test.moc"
