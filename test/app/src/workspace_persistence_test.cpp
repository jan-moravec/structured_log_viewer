/** Tests for the file with the saved windows and the copies of the sessions that belong to it. */

#include "session/log_session_presentation.hpp"
#include "session/workspace_persistence.hpp"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>

#include <cstdint>
#include <optional>

using logapp::persistence::RestorePolicy;
using logapp::persistence::Workspace;
using logapp::persistence::WorkspacePersistence;
using logapp::persistence::WorkspaceTab;
using logapp::persistence::WorkspaceWindow;

namespace
{

WorkspaceWindow MakeWindow(const QString &uuid, std::size_t tabCount, int activeIdx)
{
    WorkspaceWindow window;
    window.windowUuid = uuid;
    window.geometry = QByteArray("geom-blob");
    window.dockState = QByteArray("dock-blob");
    window.activeTabIndex = activeIdx;
    for (std::size_t i = 0; i < tabCount; ++i)
    {
        WorkspaceTab tab;
        tab.sessionUuid = uuid + QStringLiteral("-tab-%1").arg(i);
        tab.label = QStringLiteral("tab-%1.log").arg(i);
        tab.sourceMode = (i % 2 == 0) ? SessionSourceMode::File : SessionSourceMode::LiveTailFile;
        tab.restorePolicy = RestorePolicy::Restore;
        window.tabs.push_back(std::move(tab));
    }
    return window;
}

} // namespace

// NOLINTNEXTLINE(misc-use-internal-linkage): `Q_OBJECT` QtTest fixture.
class WorkspacePersistenceTest : public QObject
{
    Q_OBJECT

private:
    /** Saves a session as the history does, in the same folder. */
    [[nodiscard]] bool SaveSession(const QString &uuid) const
    {
        QFile file(mFolder->filePath(uuid + QStringLiteral(".json")));
        return file.open(QIODevice::WriteOnly) && file.write(R"({"columns":[],"filters":[]})") > 0;
    }

    std::optional<QTemporaryDir> mFolder;
    std::optional<WorkspacePersistence> mWorkspace;

private slots:
    void init()
    {
        mFolder.emplace();
        QVERIFY(mFolder->isValid());
        mWorkspace.emplace(QDir(mFolder->path()));
    }

    void cleanup()
    {
        mWorkspace.reset();
        mFolder.reset();
    }

    static void TestWorkspaceSchemaSourceModeEnumIsStable()
    {
        // Numeric values persist to disk; renumbering requires a
        // `kSchemaVersion` bump.
        QCOMPARE(static_cast<std::uint8_t>(SessionSourceMode::Empty), static_cast<std::uint8_t>(0));
        QCOMPARE(static_cast<std::uint8_t>(SessionSourceMode::File), static_cast<std::uint8_t>(1));
        QCOMPARE(static_cast<std::uint8_t>(SessionSourceMode::MultiFile), static_cast<std::uint8_t>(2));
        QCOMPARE(static_cast<std::uint8_t>(SessionSourceMode::Compressed), static_cast<std::uint8_t>(3));
        QCOMPARE(static_cast<std::uint8_t>(SessionSourceMode::Bundle), static_cast<std::uint8_t>(4));
        QCOMPARE(static_cast<std::uint8_t>(SessionSourceMode::LiveTailFile), static_cast<std::uint8_t>(5));
        QCOMPARE(static_cast<std::uint8_t>(SessionSourceMode::Network), static_cast<std::uint8_t>(6));
        QCOMPARE(static_cast<std::uint8_t>(SessionSourceMode::Stdin), static_cast<std::uint8_t>(7));
        QCOMPARE(static_cast<std::uint8_t>(SessionSourceMode::ConfigOnly), static_cast<std::uint8_t>(8));
    }

    void TestReadReturnsEmptyWhenFileMissing()
    {
        const Workspace workspace = mWorkspace->Read();
        QVERIFY(workspace.windows.empty());
        QVERIFY(workspace.mruOrder.isEmpty());
    }

    void TestAnUnknownSourceModeIsReadAsAnEmptyTab()
    {
        Workspace workspace;
        workspace.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        workspace.windows.push_back(MakeWindow(QStringLiteral("win-1"), /*tabCount=*/1, /*activeIdx=*/0));

        // A newer version can write a mode that this one does not know, and a damaged file can hold any number.
        for (const int mode : {-1, 200})
        {
            workspace.windows[0].tabs[0].sourceMode = SessionSourceMode::File;
            QVERIFY(mWorkspace->Write(workspace));
            QFile file(mWorkspace->WorkspaceFilePath());
            QVERIFY(file.open(QIODevice::ReadOnly));
            QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
            file.close();
            QJsonArray windows = root[QStringLiteral("windows")].toArray();
            QJsonObject window = windows[0].toObject();
            QJsonArray tabs = window[QStringLiteral("tabs")].toArray();
            QJsonObject tab = tabs[0].toObject();
            QVERIFY(tab.contains(QStringLiteral("sourceMode")));
            tab[QStringLiteral("sourceMode")] = mode;
            tabs[0] = tab;
            window[QStringLiteral("tabs")] = tabs;
            windows[0] = window;
            root[QStringLiteral("windows")] = windows;
            QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            file.write(QJsonDocument(root).toJson());
            file.close();

            const Workspace loaded = mWorkspace->Read();
            QCOMPARE(loaded.windows.size(), std::size_t{1});
            QCOMPARE(loaded.windows[0].tabs.size(), std::size_t{1});
            QCOMPARE(loaded.windows[0].tabs[0].sourceMode, SessionSourceMode::Empty);
            QCOMPARE(loaded.windows[0].tabs[0].label, QStringLiteral("tab-0.log"));
        }
    }

    void TestWriteReadRoundTripSingleWindow()
    {
        Workspace src;
        src.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        src.windows.push_back(MakeWindow(QStringLiteral("win-1"), /*tabCount=*/3, /*activeIdx=*/1));
        src.mruOrder = QStringList{QStringLiteral("win-1")};

        QVERIFY(mWorkspace->Write(src));

        const Workspace loaded = mWorkspace->Read();
        QCOMPARE(loaded.schemaVersion, WorkspacePersistence::SCHEMA_VERSION);
        QCOMPARE(loaded.windows.size(), std::size_t{1});
        QCOMPARE(loaded.windows[0].windowUuid, QStringLiteral("win-1"));
        QCOMPARE(loaded.windows[0].geometry, QByteArray("geom-blob"));
        QCOMPARE(loaded.windows[0].dockState, QByteArray("dock-blob"));
        QCOMPARE(loaded.windows[0].tabs.size(), std::size_t{3});
        QCOMPARE(loaded.windows[0].tabs[0].sessionUuid, QStringLiteral("win-1-tab-0"));
        QCOMPARE(loaded.windows[0].tabs[0].label, QStringLiteral("tab-0.log"));
        QVERIFY(loaded.windows[0].tabs[0].customLabel.isEmpty());
        QCOMPARE(loaded.windows[0].tabs[0].sourceMode, SessionSourceMode::File);
        QCOMPARE(loaded.windows[0].tabs[1].sourceMode, SessionSourceMode::LiveTailFile);
        QCOMPARE(loaded.windows[0].activeTabIndex, 1);
        QCOMPARE(loaded.mruOrder, QStringList{QStringLiteral("win-1")});
    }

    void TestWriteReadRoundTripMultiWindow()
    {
        Workspace src;
        src.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        src.windows.push_back(MakeWindow(QStringLiteral("win-a"), 2, 0));
        src.windows.push_back(MakeWindow(QStringLiteral("win-b"), 4, 3));
        src.mruOrder = QStringList{QStringLiteral("win-a"), QStringLiteral("win-b")};

        QVERIFY(mWorkspace->Write(src));

        const Workspace loaded = mWorkspace->Read();
        QCOMPARE(loaded.windows.size(), std::size_t{2});
        QCOMPARE(loaded.windows[0].windowUuid, QStringLiteral("win-a"));
        QCOMPARE(loaded.windows[1].windowUuid, QStringLiteral("win-b"));
        QCOMPARE(loaded.windows[1].tabs.size(), std::size_t{4});
        QCOMPARE(loaded.windows[1].activeTabIndex, 3);
        QCOMPARE(loaded.mruOrder.size(), 2);
    }

    void TestSchemaMismatchYieldsEmptyRead()
    {
        // Hand-write a doc with a bogus schema version.
        const QString path = mWorkspace->WorkspaceFilePath();
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray raw = R"({"schemaVersion": 999, "windows": []})";
        QVERIFY(file.write(raw) == raw.size());
        file.close();

        const Workspace loaded = mWorkspace->Read();
        QVERIFY(loaded.windows.empty());
    }

    void TestInvalidJsonYieldsEmptyRead()
    {
        const QString path = mWorkspace->WorkspaceFilePath();
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray raw = "{not valid json";
        QVERIFY(file.write(raw) == raw.size());
        file.close();

        const Workspace loaded = mWorkspace->Read();
        QVERIFY(loaded.windows.empty());
    }

    static void TestSanitizeClampsOversizeInput()
    {
        // Cap validation is exposed for direct verification so a
        // test does not need to hand-craft a 65-window workspace
        // through the writer just to hit the ceiling.
        Workspace ws;
        ws.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        for (std::size_t i = 0; i < WorkspacePersistence::MAX_WINDOWS + 5; ++i)
        {
            ws.windows.push_back(MakeWindow(QStringLiteral("w-%1").arg(i), 1, 0));
        }
        WorkspacePersistence::Sanitize(ws);
        QCOMPARE(ws.windows.size(), WorkspacePersistence::MAX_WINDOWS);
    }

    static void TestSanitizeDropsOversizeGeometryBlob()
    {
        Workspace ws;
        ws.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        WorkspaceWindow window = MakeWindow(QStringLiteral("win"), 1, 0);
        window.geometry = QByteArray(static_cast<int>(WorkspacePersistence::MAX_GEOMETRY_BYTES) + 1, 'x');
        ws.windows.push_back(std::move(window));
        WorkspacePersistence::Sanitize(ws);
        // Oversize blob dropped entirely so the on-disk workspace
        // never carries a truncated (unrestorable) geometry.
        QVERIFY(ws.windows[0].geometry.isEmpty());
    }

    static void TestSanitizeClampsActiveTabIndex()
    {
        Workspace ws;
        ws.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        WorkspaceWindow window = MakeWindow(QStringLiteral("win"), 3, 42);
        ws.windows.push_back(std::move(window));
        WorkspacePersistence::Sanitize(ws);
        QVERIFY(ws.windows[0].activeTabIndex >= 0);
        QVERIFY(static_cast<std::size_t>(ws.windows[0].activeTabIndex) < ws.windows[0].tabs.size());
    }

    void TestSkipPolicyRoundTrips()
    {
        Workspace src;
        src.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        WorkspaceWindow window = MakeWindow(QStringLiteral("win"), 2, 0);
        window.tabs[1].restorePolicy = RestorePolicy::Skip;
        src.windows.push_back(std::move(window));
        QVERIFY(mWorkspace->Write(src));

        const Workspace loaded = mWorkspace->Read();
        QCOMPARE(loaded.windows[0].tabs[0].restorePolicy, RestorePolicy::Restore);
        QCOMPARE(loaded.windows[0].tabs[1].restorePolicy, RestorePolicy::Skip);
    }

    void TestCustomLabelRoundTrips()
    {
        Workspace src;
        src.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        WorkspaceWindow window = MakeWindow(QStringLiteral("win"), 1, 0);
        window.tabs[0].customLabel = QStringLiteral("Incident 42");
        src.windows.push_back(std::move(window));
        QVERIFY(mWorkspace->Write(src));

        const Workspace loaded = mWorkspace->Read();
        QCOMPARE(loaded.windows[0].tabs[0].customLabel, QStringLiteral("Incident 42"));
        QCOMPARE(loaded.windows[0].tabs[0].label, QStringLiteral("tab-0.log"));
    }

    static void TestSanitizeClampsOversizeTabLabel()
    {
        Workspace ws;
        ws.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        WorkspaceWindow window = MakeWindow(QStringLiteral("win"), 1, 0);
        window.tabs[0].label =
            QString(static_cast<int>(WorkspacePersistence::MAX_TAB_LABEL_LENGTH) + 8, QLatin1Char('x'));
        window.tabs[0].customLabel =
            QString(static_cast<int>(WorkspacePersistence::MAX_TAB_LABEL_LENGTH) + 4, QLatin1Char('y'));
        ws.windows.push_back(std::move(window));
        WorkspacePersistence::Sanitize(ws);
        QCOMPARE(
            ws.windows[0].tabs[0].label.size(), static_cast<qsizetype>(WorkspacePersistence::MAX_TAB_LABEL_LENGTH)
        );
        QCOMPARE(
            ws.windows[0].tabs[0].customLabel.size(), static_cast<qsizetype>(WorkspacePersistence::MAX_TAB_LABEL_LENGTH)
        );
    }

    // Inputs above the documented read-side limits are treated as
    // corrupt, so reads fail closed instead of truncating data.

    void TestOverCapWindowsCountFailsClosedOnRead()
    {
        const QString path = mWorkspace->WorkspaceFilePath();
        QString json = QStringLiteral("{\"schemaVersion\":%1,\"windows\":[").arg(WorkspacePersistence::SCHEMA_VERSION);
        for (std::size_t i = 0; i <= WorkspacePersistence::MAX_WINDOWS; ++i)
        {
            if (i > 0)
            {
                json += QLatin1Char(',');
            }
            json += QStringLiteral("{\"windowUuid\":\"w-%1\",\"tabs\":[]}").arg(i);
        }
        json += QStringLiteral("]}");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write(json.toUtf8()) == json.toUtf8().size());
        file.close();

        const Workspace loaded = mWorkspace->Read();
        QVERIFY2(
            loaded.windows.empty(),
            "Over-cap window count must fail-closed (return empty workspace) "
            "instead of silently truncating; combined with Take()'s wipe, silent "
            "truncation would permanently destroy the surplus."
        );
    }

    void TestOverCapTabsPerWindowFailsClosedOnRead()
    {
        const QString path = mWorkspace->WorkspaceFilePath();
        QString tabs;
        for (std::size_t i = 0; i <= WorkspacePersistence::MAX_TABS_PER_WINDOW; ++i)
        {
            if (i > 0)
            {
                tabs += QLatin1Char(',');
            }
            tabs += QStringLiteral("{\"sessionUuid\":\"t-%1\",\"sourceMode\":0,\"restorePolicy\":0}").arg(i);
        }
        const QString json = QStringLiteral("{\"schemaVersion\":%1,\"windows\":[{\"windowUuid\":\"w\",\"tabs\":[")
                                 .arg(WorkspacePersistence::SCHEMA_VERSION) +
                             tabs + QStringLiteral("]}]}");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write(json.toUtf8()) == json.toUtf8().size());
        file.close();

        const Workspace loaded = mWorkspace->Read();
        // Dropping only the surplus would lose it with the next save.
        QVERIFY(loaded.windows.empty());
    }

    // A restore cap smaller than the persisted window count leaves the
    // original file intact and remembers the remainder for a later quit merge.

    void TestPlanRestoreDefersWindowsBeyondTheLimit()
    {
        constexpr std::size_t RESTORE_CAP = 5;
        constexpr std::size_t SURPLUS_COUNT = 3;
        constexpr std::size_t TOTAL = RESTORE_CAP + SURPLUS_COUNT;

        Workspace src;
        src.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        for (std::size_t i = 0; i < TOTAL; ++i)
        {
            src.windows.push_back(MakeWindow(QStringLiteral("win-%1").arg(i), 1, 0));
            src.mruOrder.append(QStringLiteral("win-%1").arg(i));
        }
        QVERIFY(mWorkspace->Write(src));

        const auto plan = WorkspacePersistence::PlanRestore(mWorkspace->Read(), RESTORE_CAP);
        QCOMPARE(plan.toRestore.windows.size(), RESTORE_CAP);
        QCOMPARE(plan.deferred.windows.size(), SURPLUS_COUNT);
        for (std::size_t i = 0; i < RESTORE_CAP; ++i)
        {
            QCOMPARE(plan.toRestore.windows[i].windowUuid, QStringLiteral("win-%1").arg(i));
        }
        for (std::size_t i = 0; i < SURPLUS_COUNT; ++i)
        {
            QCOMPARE(plan.deferred.windows[i].windowUuid, QStringLiteral("win-%1").arg(RESTORE_CAP + i));
        }

        const Workspace onDisk = mWorkspace->Read();
        QCOMPARE(onDisk.windows.size(), TOTAL);
        for (std::size_t i = 0; i < TOTAL; ++i)
        {
            QCOMPARE(onDisk.windows[i].windowUuid, QStringLiteral("win-%1").arg(i));
        }
    }

    void TestPlanRestoreDefersNothingWithinTheLimit()
    {
        Workspace src;
        src.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        src.windows.push_back(MakeWindow(QStringLiteral("win-0"), 1, 0));
        src.windows.push_back(MakeWindow(QStringLiteral("win-1"), 1, 0));
        QVERIFY(mWorkspace->Write(src));

        const auto plan = WorkspacePersistence::PlanRestore(mWorkspace->Read(), 5);
        QCOMPARE(plan.toRestore.windows.size(), std::size_t{2});
        QVERIFY(plan.deferred.windows.empty());
        QCOMPARE(mWorkspace->Read().windows.size(), std::size_t{2});
    }

    static void TestMergeCapturedWithDeferredSkipsDuplicateWindowUuids()
    {
        Workspace captured;
        captured.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        captured.windows.push_back(MakeWindow(QStringLiteral("win-0"), 1, 0));
        captured.mruOrder.append(QStringLiteral("win-0"));

        Workspace deferred;
        deferred.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        deferred.windows.push_back(MakeWindow(QStringLiteral("win-0"), 2, 0));
        deferred.windows.push_back(MakeWindow(QStringLiteral("win-5"), 1, 0));
        deferred.mruOrder.append(QStringLiteral("win-0"));
        deferred.mruOrder.append(QStringLiteral("win-5"));

        const Workspace merged = WorkspacePersistence::MergeCapturedWithDeferred(std::move(captured), deferred);
        QCOMPARE(merged.windows.size(), std::size_t{2});
        QCOMPARE(merged.windows[0].windowUuid, QStringLiteral("win-0"));
        QCOMPARE(merged.windows[0].tabs.size(), std::size_t{1});
        QCOMPARE(merged.windows[1].windowUuid, QStringLiteral("win-5"));
        QCOMPARE(merged.mruOrder.size(), 2);
        QCOMPARE(merged.mruOrder.at(0), QStringLiteral("win-0"));
        QCOMPARE(merged.mruOrder.at(1), QStringLiteral("win-5"));
    }

    // Startup restores a bounded prefix, a normal quit publishes the live
    // windows plus still-deferred remainder, and a second launch still sees
    // those deferred windows.

    void TestRestoreCapSurvivesQuitAndSecondLaunch()
    {
        constexpr std::size_t RESTORE_CAP = 5;
        constexpr std::size_t SURPLUS_COUNT = 3;
        constexpr std::size_t TOTAL = RESTORE_CAP + SURPLUS_COUNT;

        Workspace src;
        src.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        for (std::size_t i = 0; i < TOTAL; ++i)
        {
            src.windows.push_back(MakeWindow(QStringLiteral("win-%1").arg(i), 1, 0));
            src.mruOrder.append(QStringLiteral("win-%1").arg(i));
        }
        QVERIFY(mWorkspace->Write(src));

        const auto firstLaunch = WorkspacePersistence::PlanRestore(mWorkspace->Read(), RESTORE_CAP);
        QCOMPARE(firstLaunch.toRestore.windows.size(), RESTORE_CAP);
        QCOMPARE(firstLaunch.deferred.windows.size(), SURPLUS_COUNT);

        Workspace captured;
        captured.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        captured.windows = firstLaunch.toRestore.windows;
        captured.windows.pop_back();
        captured.windows.front().geometry = QByteArray("geom-after-quit");
        captured.mruOrder.append(QStringLiteral("win-0"));
        captured.mruOrder.append(QStringLiteral("win-1"));

        Workspace merged = WorkspacePersistence::MergeCapturedWithDeferred(std::move(captured), firstLaunch.deferred);
        QVERIFY(mWorkspace->Write(std::move(merged)));

        const Workspace afterQuit = mWorkspace->Read();
        QCOMPARE(afterQuit.windows.size(), (RESTORE_CAP - 1) + SURPLUS_COUNT);
        QCOMPARE(afterQuit.windows.front().windowUuid, QStringLiteral("win-0"));
        QCOMPARE(afterQuit.windows.front().geometry, QByteArray("geom-after-quit"));
        QCOMPARE(afterQuit.windows[RESTORE_CAP - 1].windowUuid, QStringLiteral("win-5"));
        for (const WorkspaceWindow &window : afterQuit.windows)
        {
            QVERIFY(window.windowUuid != QStringLiteral("win-4"));
        }

        const auto secondLaunch = WorkspacePersistence::PlanRestore(mWorkspace->Read(), RESTORE_CAP);
        QCOMPARE(secondLaunch.toRestore.windows.size(), RESTORE_CAP);
        QCOMPARE(secondLaunch.toRestore.windows.front().geometry, QByteArray("geom-after-quit"));
        QCOMPARE(secondLaunch.deferred.windows.size(), SURPLUS_COUNT - 1);
        QCOMPARE(secondLaunch.deferred.windows.front().windowUuid, QStringLiteral("win-6"));
        QCOMPARE(mWorkspace->Read().windows.size(), afterQuit.windows.size());
    }

    void TestSchemaVersionMismatchReturnsEmptyWithoutDeletingFile()
    {
        QFile file(mWorkspace->WorkspaceFilePath());
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        // Unpublished schema 2 is ignored; the file stays in place.
        file.write(
            R"({"schemaVersion":2,"windows":[{"windowUuid":"win-1","tabs":[],"activeTabIndex":0}],"mruOrder":[]})"
        );
        file.close();

        const Workspace loaded = mWorkspace->Read();
        QVERIFY(loaded.windows.empty());
        QVERIFY(QFile::exists(mWorkspace->WorkspaceFilePath()));
    }

    void TestReadRejectsOversizedWorkspaceFile()
    {
        QFile file(mWorkspace->WorkspaceFilePath());
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.resize(static_cast<qint64>(WorkspacePersistence::MAX_WORKSPACE_FILE_BYTES) + 1));
        file.close();

        const Workspace loaded = mWorkspace->Read();
        QVERIFY(loaded.windows.empty());
        QVERIFY(loaded.mruOrder.isEmpty());
        QVERIFY(QFile::exists(mWorkspace->WorkspaceFilePath()));
    }

    void TestPublishCopiesSnapshotsAndAssignsGeneration()
    {
        const QString uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(SaveSession(uuid));

        Workspace src;
        src.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        WorkspaceWindow window;
        window.windowUuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        WorkspaceTab tab;
        tab.sessionUuid = uuid;
        tab.sourceMode = SessionSourceMode::File;
        window.tabs.push_back(tab);
        src.windows.push_back(window);

        QVERIFY(mWorkspace->Publish(src));
        const Workspace loaded = mWorkspace->Read();
        QCOMPARE(loaded.generation, std::uint64_t{1});
        QCOMPARE(loaded.windows.size(), std::size_t{1});
        QCOMPARE(loaded.windows[0].tabs[0].sessionUuid, uuid);
        QVERIFY(QFile::exists(WorkspacePersistence::SessionSnapshotPath(mWorkspace->GenerationDirPath(1), uuid)));
    }

    void TestPublishClearsUuidWhenSnapshotCopyFails()
    {
        const QString missing = QUuid::createUuid().toString(QUuid::WithoutBraces);

        Workspace src;
        src.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        WorkspaceWindow window;
        window.windowUuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        WorkspaceTab tab;
        tab.sessionUuid = missing;
        tab.sourceMode = SessionSourceMode::File;
        window.tabs.push_back(tab);
        src.windows.push_back(window);

        QVERIFY(mWorkspace->Publish(src));
        const Workspace loaded = mWorkspace->Read();
        QCOMPARE(loaded.generation, std::uint64_t{1});
        QVERIFY(loaded.windows[0].tabs[0].sessionUuid.isEmpty());
    }

    void TestCrashBeforeManifestKeepsPreviousGeneration()
    {
        const QString uuid1 = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString uuid2 = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(SaveSession(uuid1));
        QVERIFY(SaveSession(uuid2));

        Workspace first;
        first.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        WorkspaceWindow window;
        window.windowUuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        WorkspaceTab tab;
        tab.sessionUuid = uuid1;
        tab.sourceMode = SessionSourceMode::File;
        window.tabs.push_back(tab);
        first.windows.push_back(window);
        QVERIFY(mWorkspace->Publish(first));
        QCOMPARE(mWorkspace->Read().generation, std::uint64_t{1});

        Workspace second = first;
        second.windows[0].tabs[0].sessionUuid = uuid2;
        QVERIFY(mWorkspace->WriteGenerationSnapshots(2, second));
        QVERIFY(QFile::exists(WorkspacePersistence::SessionSnapshotPath(mWorkspace->GenerationDirPath(2), uuid2)));

        const Workspace onDisk = mWorkspace->Read();
        QCOMPARE(onDisk.generation, std::uint64_t{1});
        QCOMPARE(onDisk.windows[0].tabs[0].sessionUuid, uuid1);
        QVERIFY(QDir(mWorkspace->GenerationDirPath(1)).exists());
        QVERIFY(QDir(mWorkspace->GenerationDirPath(2)).exists());
    }

    void TestCrashAfterManifestBeforeCollectionKeepsNewGeneration()
    {
        const QString uuid1 = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString uuid2 = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(SaveSession(uuid1));
        QVERIFY(SaveSession(uuid2));

        Workspace first;
        first.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        WorkspaceWindow window;
        window.windowUuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        WorkspaceTab tab;
        tab.sessionUuid = uuid1;
        tab.sourceMode = SessionSourceMode::File;
        window.tabs.push_back(tab);
        first.windows.push_back(window);
        QVERIFY(mWorkspace->Publish(first));

        Workspace second = first;
        second.windows[0].tabs[0].sessionUuid = uuid2;
        QVERIFY(mWorkspace->WriteGenerationSnapshots(2, second));
        second.generation = 2;
        second.schemaVersion = WorkspacePersistence::SCHEMA_VERSION;
        QVERIFY(mWorkspace->Write(second));

        const Workspace onDisk = mWorkspace->Read();
        QCOMPARE(onDisk.generation, std::uint64_t{2});
        QCOMPARE(onDisk.windows[0].tabs[0].sessionUuid, uuid2);
        QVERIFY(QDir(mWorkspace->GenerationDirPath(1)).exists());
        QVERIFY(QDir(mWorkspace->GenerationDirPath(2)).exists());

        mWorkspace->CollectSupersededGenerations(2);
        QVERIFY(!QDir(mWorkspace->GenerationDirPath(1)).exists());
        QVERIFY(QDir(mWorkspace->GenerationDirPath(2)).exists());
    }

    /** The history keeps only the latest sessions, and a window that was not restored may wait longer than that. */
    void TestASessionThatTheHistoryDroppedStaysSaved()
    {
        const QString uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        QVERIFY(SaveSession(uuid));
        Workspace workspace;
        workspace.windows.push_back({.windowUuid = QStringLiteral("window"), .tabs = {{.sessionUuid = uuid}}});
        QVERIFY(mWorkspace->Publish(workspace));
        QVERIFY(QFile::remove(mFolder->filePath(uuid + QStringLiteral(".json"))));

        QVERIFY(mWorkspace->Publish(workspace));
        const Workspace saved = mWorkspace->Read();
        QCOMPARE(saved.generation, std::uint64_t{2});
        QCOMPARE(saved.windows.front().tabs.front().sessionUuid, uuid);
        QVERIFY(
            QFile::exists(
                WorkspacePersistence::SessionSnapshotPath(mWorkspace->GenerationDirPath(saved.generation), uuid)
            )
        );
    }
};

QTEST_MAIN(WorkspacePersistenceTest)
#include "workspace_persistence_test.moc"
