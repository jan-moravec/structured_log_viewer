#include "session/session_history_manager.hpp"

#include "session/input_files.hpp"
#include "settings/app_settings.hpp"
#include "support/log_warning.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"

#include <QDeadlineTimer>
#include <QFileInfo>
#include <QLatin1String>
#include <QLockFile>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QUuid>
#include <QVariant>

#include <algorithm>
#include <chrono>
#include <exception>
#include <memory>
#include <utility>

namespace
{
constexpr char SETTINGS_SIZE_KEY[] = "recentSessions/size";
constexpr char SETTINGS_ENTRIES_GROUP[] = "recentSessions/entries";
constexpr char SETTINGS_LAST_UUID_KEY[] = "recentSessions/lastSessionUuid";
constexpr char SETTINGS_OPEN_SESSIONS_KEY[] = "recentSessions/openWindowsAtQuit";
constexpr char SETTINGS_VERSION_KEY[] = "recentSessions/version";

/** Increase it when the stored list changes in a way that old entries have to be converted. */
constexpr int CURRENT_RECENTS_VERSION = 1;

/**
 * Keeps a damaged setting from claiming millions of entries. The list may be longer than the current limit, because it
 * shrinks only when a session is saved.
 */
constexpr int CORRUPT_PROFILE_SIZE_CAP_MULTIPLIER = 4;

/** Keeps the start fast if the folder is full of leftover files. The next start deletes the rest. */
constexpr int CLEANUP_DELETIONS_PER_LAUNCH = 5000;

/**
 * How long to wait for the lock file.
 *
 * The short time is for changes while the user works, because the window does not react during the wait. The long one
 * is for removing sessions, for the start and for quitting, where losing the change would be worse than waiting.
 */
constexpr std::chrono::milliseconds WRITE_LOCK_TIMEOUT_RUNTIME{1500};
constexpr std::chrono::milliseconds WRITE_LOCK_TIMEOUT_SHUTDOWN{5000};

QString EntryKey(int index, const QString &field)
{
    return QStringLiteral("%1/%2/%3").arg(QLatin1String(SETTINGS_ENTRIES_GROUP)).arg(index).arg(field);
}

/** An unknown number comes from a newer program. The entry then has no icon, but it still opens. */
RecentSessionEntry::Kind KindOf(int saved)
{
    switch (static_cast<RecentSessionEntry::Kind>(saved))
    {
    case RecentSessionEntry::Kind::FollowedFile:
        return RecentSessionEntry::Kind::FollowedFile;
    case RecentSessionEntry::Kind::NetworkStream:
        return RecentSessionEntry::Kind::NetworkStream;
    case RecentSessionEntry::Kind::Files:
        break;
    }
    return RecentSessionEntry::Kind::Files;
}

/**
 * Waits for a lock file, also where Qt gives up at once.
 *
 * On Windows, a virus scanner may keep the previous lock file open while it is being deleted. Qt reports that as a
 * missing permission and does not wait, so try again until the time is up. On other platforms a missing permission is
 * permanent.
 */
bool TryLockWithinTimeout(QLockFile &lock, std::chrono::milliseconds timeout)
{
#ifdef Q_OS_WIN
    constexpr int PERMISSION_RETRY_INTERVAL_MS = 10;
    const QDeadlineTimer deadline(timeout);
    while (!lock.tryLock(static_cast<int>(deadline.remainingTime())))
    {
        if (lock.error() != QLockFile::PermissionError || deadline.hasExpired())
        {
            return false;
        }
        QThread::msleep(PERMISSION_RETRY_INTERVAL_MS);
    }
    return true;
#else
    return lock.tryLock(static_cast<int>(timeout.count()));
#endif
}

} // namespace

QDir SessionHistoryManager::DefaultSessionsDir()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty())
    {
        // Some systems have no such folder.
        base = QDir::tempPath();
    }
    return QDir(base).filePath(QStringLiteral("sessions"));
}

SessionHistoryManager::SessionHistoryManager(
    const AppSettings &settings,
    const QDir &sessionsDir,
    std::unique_ptr<IRecentsIndexStorage> indexStorage,
    QObject *parent
)
    : QObject(parent), mSettings(settings), mSessionsDir(sessionsDir), mIndexStorage(std::move(indexStorage))
{
    Q_ASSERT(mIndexStorage != nullptr);
}

SessionHistoryManager::~SessionHistoryManager() = default;

std::unique_ptr<QLockFile> SessionHistoryManager::TakeLockFile(std::chrono::milliseconds timeout)
{
    if (!mSessionsDir.exists() && !mSessionsDir.mkpath(QStringLiteral(".")))
    {
        return nullptr;
    }
    auto lock = std::make_unique<QLockFile>(mSessionsDir.filePath(QStringLiteral("recents.lock")));
    // After this time the lock of a program that crashed may be taken over.
    constexpr int STALE_LOCK_TIMEOUT_MS = 30 * 1000;
    lock->setStaleLockTime(STALE_LOCK_TIMEOUT_MS);
    if (TryLockWithinTimeout(*lock, timeout))
    {
        return lock;
    }
    if (!mHasWarnedAboutLock.exchange(true))
    {
        // The code tells whether the lock was busy or could not be created.
        logapp::LogWarning() << "SessionHistoryManager: the lock file was not free after" << timeout.count()
                             << "ms (error code:" << static_cast<int>(lock->error())
                             << "); later failures are not reported.";
    }
    return nullptr;
}

QList<RecentSessionEntry> SessionHistoryManager::List() const
{
    const QMutexLocker lock(&mMutex);
    return mIndexStorage->Read();
}

QString SessionHistoryManager::WriteSnapshot(const loglib::LogConfiguration &configuration, const QString &reuseUuid)
{
    return WriteSnapshotAndPublish(configuration, reuseUuid, /*publishOpenWindow=*/false);
}

QString SessionHistoryManager::WriteSnapshotAndPublish(
    const loglib::LogConfiguration &configuration, const QString &reuseUuid, bool publishOpenWindow, bool *publishedOut
)
{
    if (publishedOut != nullptr)
    {
        *publishedOut = false;
    }
    QString uuid = reuseUuid.isEmpty() ? FreeEntryOf(configuration.source) : reuseUuid;
    if (uuid.isEmpty())
    {
        uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    else if (!logapp::LooksLikeUuid(uuid))
    {
        // The id becomes a file name, so it must not contain a path.
        logapp::LogWarning() << "WriteSnapshot rejecting non-uuid reuseUuid:" << uuid;
        return {};
    }

    // Announce the change after both locks are free, so that a slot can change the list, too.
    bool changedFired = false;
    {
        // Wait for the lock file before taking the mutex. Otherwise, reading the list would have to wait as well.
        const std::unique_ptr<QLockFile> lockFile = TakeLockFile(WRITE_LOCK_TIMEOUT_RUNTIME);
        if (lockFile == nullptr)
        {
            return {};
        }

        const QMutexLocker lock(&mMutex);

        const QString jsonPath = PathForUuid(uuid);
        if (jsonPath.isEmpty())
        {
            return {};
        }

        try
        {
            loglib::SaveConfiguration(configuration, logapp::QStringToFsPath(jsonPath), loglib::SaveScope::Full);

            QList<RecentSessionEntry> entries = mIndexStorage->Read();

            RecentSessionEntry entry = MakeEntryMetadata(configuration);
            entry.uuid = uuid;
            entry.timestampMsEpoch = QDateTime::currentMSecsSinceEpoch();

            // Saving the first session again changes only its time, which is not worth writing the whole list.
            const auto it = std::find_if(entries.begin(), entries.end(), [&](const RecentSessionEntry &e) {
                return e.uuid == uuid;
            });
            const bool inPlaceFastPath = it != entries.end() && it == entries.begin() && it->label == entry.label &&
                                         it->primaryLocator == entry.primaryLocator &&
                                         it->fileCount == entry.fileCount && it->kind == entry.kind &&
                                         it->liveKey == entry.liveKey;
            if (inPlaceFastPath)
            {
                const std::optional<QString> currentLast = mIndexStorage->ReadLastUuid();
                if (!currentLast.has_value() || *currentLast != uuid)
                {
                    mIndexStorage->WriteLastUuid(uuid);
                }
            }
            else
            {
                if (it != entries.end())
                {
                    entries.erase(it);
                }
                entries.prepend(entry);

                const QStringList evictedUuids = EvictLocked(entries);

                // Write the list before deleting files. After a crash in between there are files too many, which
                // CleanupOrphanFiles deletes, and no entries without a file.
                mIndexStorage->Write(entries);
                mIndexStorage->WriteLastUuid(uuid);

                for (const QString &evictedUuid : evictedUuids)
                {
                    RemoveUuidFileLocked(evictedUuid);
                }
            }

            // The lock is taken already, so mark the session as open now.
            if (publishOpenWindow && mPublishingEnabled)
            {
                QStringList open = mIndexStorage->ReadOpenSessions();
                if (!open.contains(uuid))
                {
                    open.append(uuid);
                    mIndexStorage->WriteOpenSessions(open);
                }
                if (publishedOut != nullptr)
                {
                    *publishedOut = true;
                }
            }
        }
        catch (const std::exception &e)
        {
            logapp::LogWarning() << "WriteSnapshot failed:" << e.what();
            return {};
        }

        changedFired = true;
    }

    if (changedFired)
    {
        emit changed();
    }
    return uuid;
}

bool SessionHistoryManager::Touch(const QString &uuid)
{
    if (uuid.isEmpty() || !logapp::LooksLikeUuid(uuid))
    {
        return false;
    }

    // Look before waiting for the lock. The entry can still disappear until then.
    {
        const QMutexLocker peekLock(&mMutex);
        const QList<RecentSessionEntry> peek = mIndexStorage->Read();
        const auto found =
            std::find_if(peek.begin(), peek.end(), [&](const RecentSessionEntry &e) { return e.uuid == uuid; });
        if (found == peek.end())
        {
            return false;
        }
    }

    const std::unique_ptr<QLockFile> lockFile = TakeLockFile(WRITE_LOCK_TIMEOUT_RUNTIME);
    if (lockFile == nullptr)
    {
        return false;
    }

    bool bumped = false;
    bool changedFired = false;
    {
        const QMutexLocker lock(&mMutex);
        try
        {
            QList<RecentSessionEntry> entries = mIndexStorage->Read();

            const auto it = std::find_if(entries.begin(), entries.end(), [&](const RecentSessionEntry &e) {
                return e.uuid == uuid;
            });
            if (it == entries.end())
            {
                // Another program removed the entry during the wait.
                bumped = false;
            }
            else
            {
                RecentSessionEntry refreshed = *it;
                refreshed.timestampMsEpoch = QDateTime::currentMSecsSinceEpoch();
                entries.erase(it);
                entries.prepend(refreshed);

                mIndexStorage->Write(entries);
                const std::optional<QString> currentLast = mIndexStorage->ReadLastUuid();
                if (!currentLast.has_value() || *currentLast != uuid)
                {
                    mIndexStorage->WriteLastUuid(uuid);
                }

                bumped = true;
                changedFired = true;
            }
        }
        catch (const std::exception &e)
        {
            logapp::LogWarning() << "Touch failed:" << e.what();
            return false;
        }
    }

    if (changedFired)
    {
        emit changed();
    }
    return bumped;
}

void SessionHistoryManager::Hold(const QString &uuid)
{
    if (!uuid.isEmpty())
    {
        ++mHeldUuids[uuid];
    }
}

void SessionHistoryManager::Release(const QString &uuid)
{
    if (const auto held = mHeldUuids.find(uuid); held != mHeldUuids.end() && --held.value() == 0)
    {
        mHeldUuids.erase(held);
    }
}

bool SessionHistoryManager::IsHeld(const QString &uuid) const
{
    return mHeldUuids.contains(uuid);
}

bool SessionHistoryManager::Contains(const QString &uuid) const
{
    const QList<RecentSessionEntry> entries = List();
    return std::ranges::any_of(entries, [&](const RecentSessionEntry &entry) { return entry.uuid == uuid; });
}

QString SessionHistoryManager::LiveKeyOf(const std::optional<loglib::SourceDescriptor> &source)
{
    if (!source.has_value() || source->locators.empty())
    {
        return {};
    }
    if (source->kind == loglib::SourceDescriptor::Kind::NetworkStream)
    {
        // Such a session comes from a file and must not replace the entry of a stream that the user opened.
        if (source->listener.has_value() && source->listener->askBeforeStart)
        {
            return {};
        }
        // Only one listener can have the port, with or without encryption.
        QString address = QString::fromStdString(source->locators.front().key);
        return address.replace(QStringLiteral("tcp+tls://"), QStringLiteral("tcp://"));
    }
    return source->follow ? QString::fromStdString(MainLocatorOf(*source).key) : QString();
}

QString SessionHistoryManager::FreeEntryOf(const std::optional<loglib::SourceDescriptor> &source) const
{
    const QString key = LiveKeyOf(source);
    if (key.isEmpty())
    {
        return {};
    }
    const QList<RecentSessionEntry> entries = List();
    const auto entry = std::ranges::find_if(entries, [&](const RecentSessionEntry &candidate) {
        return candidate.liveKey == key && !IsHeld(candidate.uuid);
    });
    return entry == entries.end() ? QString() : entry->uuid;
}

void SessionHistoryManager::Remove(const QString &uuid)
{
    if (uuid.isEmpty() || !logapp::LooksLikeUuid(uuid))
    {
        return;
    }

    bool changedFired = false;
    {
        const std::unique_ptr<QLockFile> lockFile = TakeLockFile(WRITE_LOCK_TIMEOUT_SHUTDOWN);
        if (lockFile == nullptr)
        {
            return;
        }

        const QMutexLocker lock(&mMutex);
        try
        {
            QList<RecentSessionEntry> entries = mIndexStorage->Read();

            const auto it = std::find_if(entries.begin(), entries.end(), [&](const RecentSessionEntry &e) {
                return e.uuid == uuid;
            });
            if (it == entries.end())
            {
                return;
            }

            entries.erase(it);

            // As in WriteSnapshotAndPublish, the list goes first.
            mIndexStorage->Write(entries);

            const std::optional<QString> currentLast = mIndexStorage->ReadLastUuid();
            if (currentLast.has_value() && *currentLast == uuid)
            {
                const std::optional<QString> next =
                    entries.isEmpty() ? std::optional<QString>{} : std::optional<QString>{entries.front().uuid};
                mIndexStorage->WriteLastUuid(next);
            }

            RemoveUuidFileLocked(uuid);

            changedFired = true;
        }
        catch (const std::exception &e)
        {
            logapp::LogWarning() << "Remove failed:" << e.what();
            return;
        }
    }

    if (changedFired)
    {
        emit changed();
    }
}

void SessionHistoryManager::Clear()
{
    bool changedFired = false;
    {
        const std::unique_ptr<QLockFile> lockFile = TakeLockFile(WRITE_LOCK_TIMEOUT_SHUTDOWN);
        if (lockFile == nullptr)
        {
            return;
        }

        const QMutexLocker lock(&mMutex);
        try
        {
            const QList<RecentSessionEntry> entries = mIndexStorage->Read();

            // As in WriteSnapshotAndPublish, the list goes first.
            mIndexStorage->Write({});
            mIndexStorage->WriteLastUuid(std::nullopt);

            for (const auto &e : entries)
            {
                RemoveUuidFileLocked(e.uuid);
            }

            changedFired = true;
        }
        catch (const std::exception &e)
        {
            logapp::LogWarning() << "Clear failed:" << e.what();
            return;
        }
    }

    if (changedFired)
    {
        emit changed();
    }
}

std::optional<QString> SessionHistoryManager::LastSessionPath() const
{
    const QMutexLocker lock(&mMutex);
    const std::optional<QString> uuid = mIndexStorage->ReadLastUuid();
    if (!uuid.has_value() || uuid->isEmpty())
    {
        return std::nullopt;
    }

    QString path = PathForUuid(*uuid);
    if (path.isEmpty() || !QFileInfo::exists(path))
    {
        return std::nullopt;
    }
    return path;
}

QString SessionHistoryManager::PathForUuid(const QString &uuid) const
{
    if (!logapp::LooksLikeUuid(uuid))
    {
        return {};
    }
    return mSessionsDir.filePath(uuid + QStringLiteral(".json"));
}

QString SessionHistoryManager::BuildLabel(const loglib::LogConfiguration &configuration)
{
    // WriteSnapshotAndPublish recognizes an unchanged entry by its label, so everything in the label must come from the
    // source.
    if (!configuration.source.has_value() || configuration.source->locators.empty())
    {
        return QStringLiteral("(no source)");
    }

    const QString primary = QString::fromStdString(MainLocatorOf(*configuration.source).path);
    // An address has no file name.
    QString primaryLabel;
    if (configuration.source->kind == loglib::SourceDescriptor::Kind::NetworkStream ||
        configuration.source->kind == loglib::SourceDescriptor::Kind::Stdin)
    {
        primaryLabel = primary;
    }
    else
    {
        primaryLabel = QFileInfo(primary).fileName();
        if (primaryLabel.isEmpty())
        {
            primaryLabel = primary;
        }
    }
    const auto extra = static_cast<int>(configuration.source->locators.size()) - 1;
    // Which rotated files a followed file has changes while it is open.
    if (extra <= 0 || configuration.source->follow)
    {
        return primaryLabel;
    }
    return QStringLiteral("%1 + %2 more").arg(primaryLabel).arg(extra);
}

RecentSessionEntry SessionHistoryManager::MakeEntryMetadata(const loglib::LogConfiguration &configuration)
{
    RecentSessionEntry entry;
    entry.label = BuildLabel(configuration);
    if (configuration.source.has_value() && !configuration.source->locators.empty())
    {
        const loglib::SourceDescriptor &source = *configuration.source;
        if (source.kind == loglib::SourceDescriptor::Kind::NetworkStream)
        {
            entry.kind = RecentSessionEntry::Kind::NetworkStream;
        }
        else if (source.follow)
        {
            entry.kind = RecentSessionEntry::Kind::FollowedFile;
        }
        entry.liveKey = LiveKeyOf(configuration.source);
        entry.primaryLocator = QString::fromStdString(MainLocatorOf(source).path);
        entry.fileCount = static_cast<int>(configuration.source->locators.size());
    }
    return entry;
}

void SessionHistoryManager::RemoveUuidFileLocked(const QString &uuid) const
{
    const QString path = PathForUuid(uuid);
    if (path.isEmpty())
    {
        return;
    }
    if (QFileInfo::exists(path))
    {
        // If this fails, CleanupOrphanFiles tries again at the next start.
        QFile(path).remove();
    }
}

QStringList SessionHistoryManager::EvictLocked(QList<RecentSessionEntry> &entries)
{
    QStringList evictedUuids;
    const int cap = mSettings.MaxRecentSessions();
    while (entries.size() > cap)
    {
        const RecentSessionEntry evicted = entries.takeLast();
        evictedUuids.append(evicted.uuid);
    }
    return evictedUuids;
}

QStringList SessionHistoryManager::OpenSessions() const
{
    const QMutexLocker lock(&mMutex);
    return mIndexStorage->ReadOpenSessions();
}

QStringList SessionHistoryManager::TakeOpenSessions()
{
    const std::unique_ptr<QLockFile> lockFile = TakeLockFile(WRITE_LOCK_TIMEOUT_SHUTDOWN);
    if (lockFile == nullptr)
    {
        // Another program may be restoring these sessions right now.
        return {};
    }
    const QMutexLocker lock(&mMutex);
    const QStringList uuids = mIndexStorage->ReadOpenSessions();
    mIndexStorage->WriteOpenSessions({});
    return uuids;
}

bool SessionHistoryManager::AddOpenSession(const QString &uuid)
{
    if (uuid.isEmpty() || !mPublishingEnabled)
    {
        return false;
    }
    const std::unique_ptr<QLockFile> lockFile = TakeLockFile(WRITE_LOCK_TIMEOUT_RUNTIME);
    if (lockFile == nullptr)
    {
        return false;
    }
    const QMutexLocker lock(&mMutex);
    QStringList uuids = mIndexStorage->ReadOpenSessions();
    if (!uuids.contains(uuid))
    {
        uuids.append(uuid);
        mIndexStorage->WriteOpenSessions(uuids);
    }
    return true;
}

void SessionHistoryManager::AddOpenSessions(const QStringList &uuids)
{
    if (uuids.isEmpty() || !mPublishingEnabled)
    {
        return;
    }
    const std::unique_ptr<QLockFile> lockFile = TakeLockFile(WRITE_LOCK_TIMEOUT_SHUTDOWN);
    if (lockFile == nullptr)
    {
        return;
    }
    const QMutexLocker lock(&mMutex);
    const QStringList before = mIndexStorage->ReadOpenSessions();
    QStringList merged = before + uuids;
    merged.removeAll(QString());
    merged.removeDuplicates();
    if (merged != before)
    {
        mIndexStorage->WriteOpenSessions(merged);
    }
}

void SessionHistoryManager::RemoveOpenSession(const QString &uuid)
{
    if (uuid.isEmpty() || !mPublishingEnabled)
    {
        return;
    }
    const std::unique_ptr<QLockFile> lockFile = TakeLockFile(WRITE_LOCK_TIMEOUT_RUNTIME);
    if (lockFile == nullptr)
    {
        // The session is restored although it was closed, which does no harm.
        return;
    }
    const QMutexLocker lock(&mMutex);
    QStringList uuids = mIndexStorage->ReadOpenSessions();
    if (uuids.removeOne(uuid))
    {
        mIndexStorage->WriteOpenSessions(uuids);
    }
}

void SessionHistoryManager::SetPublishingEnabled(bool enabled) noexcept
{
    mPublishingEnabled = enabled;
}

SessionHistoryManager::CleanupReport SessionHistoryManager::CleanupOrphanFiles()
{
    CleanupReport report;
    if (!mSessionsDir.exists())
    {
        return report;
    }

    // Without the lock, a file that another program has just written would look like a leftover.
    const std::unique_ptr<QLockFile> lockFile = TakeLockFile(WRITE_LOCK_TIMEOUT_RUNTIME);
    if (lockFile == nullptr)
    {
        return report;
    }

    const QMutexLocker lock(&mMutex);
    QSet<QString> known;
    QStringList jsonFiles;
    try
    {
        const QList<RecentSessionEntry> entries = mIndexStorage->Read();
        known.reserve(entries.size());
        for (const RecentSessionEntry &entry : entries)
        {
            known.insert(entry.uuid);
        }

        // The second pattern finds files that were not completed because of a crash.
        jsonFiles = mSessionsDir.entryList({QStringLiteral("*.json"), QStringLiteral("*.json.*.tmp")}, QDir::Files);
    }
    catch (const std::exception &e)
    {
        logapp::LogWarning() << "CleanupOrphanFiles: storage read failed:" << e.what();
        return report;
    }

    static const QString TMP_SUFFIX = QStringLiteral(".tmp");
    static const QString TMP_INFIX = QStringLiteral(".json.");
    static const QString JSON_SUFFIX = QStringLiteral(".json");
    for (const QString &fileName : jsonFiles)
    {
        if (report.deletedCount >= CLEANUP_DELETIONS_PER_LAUNCH)
        {
            logapp::LogWarning() << "CleanupOrphanFiles: hit per-launch deletion cap of" << CLEANUP_DELETIONS_PER_LAUNCH
                                 << "; the rest will be swept next launch.";
            report.capped = true;
            break;
        }
        // Both kinds of files start with the id. The complete base name of the second kind would contain more than
        // that.
        QString stem;
        if (fileName.endsWith(TMP_SUFFIX))
        {
            stem = fileName.left(fileName.indexOf(TMP_INFIX));
        }
        else if (fileName.endsWith(JSON_SUFFIX))
        {
            stem = fileName.left(fileName.size() - JSON_SUFFIX.size());
        }
        else
        {
            continue;
        }
        if (known.contains(stem))
        {
            continue;
        }
        // The user may keep other files in this folder.
        if (!logapp::LooksLikeUuid(stem))
        {
            continue;
        }
        if (QFile(mSessionsDir.filePath(fileName)).remove())
        {
            ++report.deletedCount;
        }
    }
    return report;
}

QSettings &QSettingsRecentsIndexStorage::Saved() const
{
    mStore.sync();
    return mStore;
}

QList<RecentSessionEntry> QSettingsRecentsIndexStorage::Read() const
{
    const QSettings &settings = Saved();
    int size = settings.value(QLatin1String(SETTINGS_SIZE_KEY), 0).toInt();
    constexpr int CORRUPT_PROFILE_CAP = AppSettings::HIGHEST_MAX_RECENT_SESSIONS * CORRUPT_PROFILE_SIZE_CAP_MULTIPLIER;
    if (size < 0)
    {
        size = 0;
    }
    else if (size > CORRUPT_PROFILE_CAP)
    {
        logapp::LogWarning() << "QSettingsRecentsIndexStorage::Read: capping recentSessions/size from" << size << "to"
                             << CORRUPT_PROFILE_CAP << "(corrupt profile suspected).";
        size = CORRUPT_PROFILE_CAP;
    }

    QList<RecentSessionEntry> out;
    out.reserve(size);
    for (int i = 0; i < size; ++i)
    {
        RecentSessionEntry entry;
        entry.uuid = settings.value(EntryKey(i, QStringLiteral("uuid"))).toString();
        if (entry.uuid.isEmpty())
        {
            continue;
        }
        // The id becomes a file name, so it must not contain a path.
        if (!logapp::LooksLikeUuid(entry.uuid))
        {
            logapp::LogWarning() << "QSettingsRecentsIndexStorage::Read: dropping malformed uuid at slot" << i << ":"
                                 << entry.uuid;
            continue;
        }
        entry.label = settings.value(EntryKey(i, QStringLiteral("label"))).toString();
        entry.primaryLocator = settings.value(EntryKey(i, QStringLiteral("primary"))).toString();
        entry.fileCount = settings.value(EntryKey(i, QStringLiteral("fileCount")), 0).toInt();
        entry.timestampMsEpoch = settings.value(EntryKey(i, QStringLiteral("ts")), 0).toLongLong();
        entry.kind = KindOf(settings.value(EntryKey(i, QStringLiteral("kind")), 0).toInt());
        entry.liveKey = settings.value(EntryKey(i, QStringLiteral("liveKey"))).toString();
        out.push_back(std::move(entry));
    }
    return out;
}

void QSettingsRecentsIndexStorage::Write(const QList<RecentSessionEntry> &entries)
{
    QSettings &settings = Saved();

    // A shorter list would otherwise leave entries behind.
    settings.beginGroup(QLatin1String(SETTINGS_ENTRIES_GROUP));
    settings.remove(QString());
    settings.endGroup();

    // Write the entries before their number. After a crash in between, the old number still counts.
    for (int i = 0; i < entries.size(); ++i)
    {
        const auto &e = entries[i];
        settings.setValue(EntryKey(i, QStringLiteral("uuid")), e.uuid);
        settings.setValue(EntryKey(i, QStringLiteral("label")), e.label);
        settings.setValue(EntryKey(i, QStringLiteral("primary")), e.primaryLocator);
        settings.setValue(EntryKey(i, QStringLiteral("fileCount")), e.fileCount);
        settings.setValue(EntryKey(i, QStringLiteral("ts")), e.timestampMsEpoch);
        settings.setValue(EntryKey(i, QStringLiteral("kind")), static_cast<int>(e.kind));
        settings.setValue(EntryKey(i, QStringLiteral("liveKey")), e.liveKey);
    }
    Sync("Write entries");

    settings.setValue(QLatin1String(SETTINGS_SIZE_KEY), entries.size());
    settings.setValue(QLatin1String(SETTINGS_VERSION_KEY), CURRENT_RECENTS_VERSION);
    Sync("Write size");
}

std::optional<QString> QSettingsRecentsIndexStorage::ReadLastUuid() const
{
    const QSettings &settings = Saved();
    const QVariant raw = settings.value(QLatin1String(SETTINGS_LAST_UUID_KEY));
    if (!raw.isValid())
    {
        return std::nullopt;
    }
    QString value = raw.toString();
    if (value.isEmpty())
    {
        return std::nullopt;
    }
    return value;
}

void QSettingsRecentsIndexStorage::WriteLastUuid(const std::optional<QString> &uuid)
{
    QSettings &settings = Saved();
    if (uuid.has_value() && !uuid->isEmpty())
    {
        settings.setValue(QLatin1String(SETTINGS_LAST_UUID_KEY), *uuid);
    }
    else
    {
        settings.remove(QLatin1String(SETTINGS_LAST_UUID_KEY));
    }
    Sync("WriteLastUuid");
}

QStringList QSettingsRecentsIndexStorage::ReadOpenSessions() const
{
    const QSettings &settings = Saved();
    return settings.value(QLatin1String(SETTINGS_OPEN_SESSIONS_KEY)).toStringList();
}

void QSettingsRecentsIndexStorage::WriteOpenSessions(const QStringList &uuids)
{
    QSettings &settings = Saved();
    if (uuids.isEmpty())
    {
        settings.remove(QLatin1String(SETTINGS_OPEN_SESSIONS_KEY));
    }
    else
    {
        settings.setValue(QLatin1String(SETTINGS_OPEN_SESSIONS_KEY), uuids);
    }
    Sync("WriteOpenSessions");
}

void QSettingsRecentsIndexStorage::Sync(const char *context)
{
    mStore.sync();
    if (mStore.status() != QSettings::NoError && !std::exchange(mHasWarned, true))
    {
        logapp::LogWarning() << "QSettings::sync() returned" << static_cast<int>(mStore.status()) << "after" << context
                             << "; later failures are not reported.";
    }
}
