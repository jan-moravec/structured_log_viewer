/**
 * @brief The sessions that the program remembers between runs.
 *
 * It backs the Recent Sessions menu and knows which sessions were open when the program quit. LogSession tells whether
 * a session can be stored, and WorkspacePersistence adds the windows and tabs.
 */
#pragma once

#include <loglib/config/log_configuration.hpp>

#include <QDateTime>
#include <QDir>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <atomic>
#include <chrono>
#include <memory>
#include <optional>

class AppSettings;
class QLockFile;
class QSettings;

/**
 * @brief One entry of the Recent Sessions menu.
 *
 * The menu needs only this, so the file of a session is read when the user opens it.
 */
struct RecentSessionEntry
{
    /** @brief What happens when the entry is opened. The settings store the numbers. */
    enum class Kind : int
    {
        /** @brief The files are read once. */
        Files = 0,
        /** @brief A file is read as it is then, and followed. */
        FollowedFile = 1,
        /** @brief The program listens on the address, and the table starts empty. */
        NetworkStream = 2,
    };

    /** @brief The id of the session, which is also the name of its file. */
    QString uuid;
    QString label;
    /** @brief The path of the main file or the address, for the tooltip. */
    QString primaryLocator;
    int fileCount = 0;
    qint64 timestampMsEpoch = 0;
    Kind kind = Kind::Files;
    /**
     * @brief Identifies the followed file or the address, because each of them has one entry. Empty for files that are
     * read once, and for a listener that the user has not allowed yet.
     */
    QString liveKey;
};

/**
 * @brief Where the list of recent sessions is kept. Tests replace it with one in memory.
 *
 * SessionHistoryManager calls it from one thread at a time.
 */
class IRecentsIndexStorage
{
public:
    virtual ~IRecentsIndexStorage() = default;

    virtual QList<RecentSessionEntry> Read() const = 0;
    virtual void Write(const QList<RecentSessionEntry> &entries) = 0;
    virtual std::optional<QString> ReadLastUuid() const = 0;
    virtual void WriteLastUuid(const std::optional<QString> &uuid) = 0;
    /** @brief The ids of the sessions that are marked as open. */
    virtual QStringList ReadOpenSessions() const = 0;
    virtual void WriteOpenSessions(const QStringList &uuids) = 0;
};

/**
 * @brief Stores sessions, lists the recent ones and remembers which were open.
 *
 * Application owns the only instance and hands it to every window. Each session is a file in the sessions folder
 * and has the same format as a configuration that the user saves with everything in it.
 *
 * Several running programs share the folder and the settings, so every change takes a lock file. If the lock is not
 * free in time, the change is dropped, because writing without it could damage the list. Take the lock file before a
 * mutex, so that nobody waits for the mutex while the file is busy.
 */
class SessionHistoryManager : public QObject
{
    Q_OBJECT
public:
    /**
     * @brief Reads the saved list of recent sessions.
     * @param settings Tells how many sessions to keep. Not owned, and must outlive this object.
     */
    SessionHistoryManager(
        const AppSettings &settings,
        const QDir &sessionsDir,
        std::unique_ptr<IRecentsIndexStorage> indexStorage,
        QObject *parent = nullptr
    );
    ~SessionHistoryManager() override;

    Q_DISABLE_COPY_MOVE(SessionHistoryManager)

    /**
     * @brief The recent sessions, starting with the newest.
     *
     * It does not wait for the lock file. While another program writes, the list may be slightly out of date.
     */
    [[nodiscard]] QList<RecentSessionEntry> List() const;

    /** @brief Like WriteSnapshotAndPublish, but does not mark the session as open. */
    QString WriteSnapshot(const loglib::LogConfiguration &configuration, const QString &reuseUuid = QString());

    /**
     * @brief Saves a session and moves it to the top of the list.
     *
     * @param reuseUuid The id of a session that was saved before and is saved again. If it is empty, a live source
     * updates the entry that it has already, unless an open session uses that one. Everything else gets a new entry.
     * @param publishOpenWindow Whether to mark the session as open, as AddOpenSession does. Doing both at once takes
     * the lock only once.
     * @param publishedOut Receives whether the session is marked as open now.
     * @return The id of the session, or an empty string if it was not saved.
     */
    QString WriteSnapshotAndPublish(
        const loglib::LogConfiguration &configuration,
        const QString &reuseUuid,
        bool publishOpenWindow,
        bool *publishedOut = nullptr
    );

    /**
     * @brief Moves a session to the top of the list, because the user opened it.
     *
     * @return False if the session is not in the list or the lock was not free. Do not mark it as open then.
     */
    [[nodiscard]] bool Touch(const QString &uuid);

    /**
     * @brief Tells that an open session is saved under this id, so that no other session takes the entry over.
     *
     * Several sessions can use the same id. Each of them has to release it.
     */
    void Hold(const QString &uuid);
    void Release(const QString &uuid);
    [[nodiscard]] bool IsHeld(const QString &uuid) const;

    /** @brief Whether the list has a session with this id. */
    [[nodiscard]] bool Contains(const QString &uuid) const;

    /** @brief The key of a live source, which is empty for anything else. See RecentSessionEntry::liveKey. */
    [[nodiscard]] static QString LiveKeyOf(const std::optional<loglib::SourceDescriptor> &source);

    /** @brief Removes a session from the list and deletes its file. */
    void Remove(const QString &uuid);

    /** @brief Removes all sessions and deletes their files. */
    void Clear();

    /**
     * @brief The file of the session that was saved or opened last, if it still exists. It is restored when no other
     * session is marked as open.
     */
    [[nodiscard]] std::optional<QString> LastSessionPath() const;

    /**
     * @brief The file of a session. Empty if the id is not a UUID, so that a damaged setting cannot name any other
     * path.
     */
    [[nodiscard]] QString PathForUuid(const QString &uuid) const;

    [[nodiscard]] QDir SessionsDir() const
    {
        return mSessionsDir;
    }

    /**
     * @brief The sessions folder of this user. The lock file is also there, so every program has to use the same one.
     */
    [[nodiscard]] static QDir DefaultSessionsDir();

    /**
     * @brief The automatic name of a session, for the Recent Sessions menu and the tabs.
     *
     * It is the file name, with the number of further files if there are any. A followed file is named without its
     * rotated files, and a stream by its address.
     */
    [[nodiscard]] static QString BuildLabel(const loglib::LogConfiguration &configuration);

    /**
     * @brief The ids of the sessions that are marked as open.
     *
     * Like List, it does not wait for the lock file.
     */
    [[nodiscard]] QStringList OpenSessions() const;

    /**
     * @brief Hands out the ids of the sessions marked as open and removes the marks.
     *
     * Doing both under one lock keeps two programs from restoring the same sessions, and a crash during the restore
     * from repeating at every start. Gives nothing if the lock was not free.
     */
    [[nodiscard]] QStringList TakeOpenSessions();

    /**
     * @brief Marks a session as open, so that the next start restores it.
     *
     * @return Whether it is marked now. False if the lock was not free or publishing is off.
     */
    [[nodiscard]] bool AddOpenSession(const QString &uuid);

    /** @brief Marks several sessions as open while taking the lock only once, which keeps quitting fast. */
    void AddOpenSessions(const QStringList &uuids);

    /** @brief Removes the mark, because the user closed the session. */
    void RemoveOpenSession(const QString &uuid);

    /**
     * @brief Turns the marks for open sessions on or off. Call it before the first window opens.
     *
     * A second instance that was started on purpose turns them off, so that it does not change what the first one
     * restores. TakeOpenSessions works anyway.
     */
    void SetPublishingEnabled(bool enabled) noexcept;

    /** @brief What CleanupOrphanFiles did. It is capped if there were too many files for one start. */
    struct CleanupReport
    {
        int deletedCount = 0;
        bool capped = false;
    };

    /**
     * @brief Deletes session files that are not in the list.
     *
     * A crash between writing the file and the list leaves such files behind.
     */
    [[nodiscard]] CleanupReport CleanupOrphanFiles();

signals:
    /** @brief The list changed. All locks are free again, so a slot may change the list, too. */
    void changed();

private:
    /** @brief Everything of an entry except its id and time. */
    [[nodiscard]] static RecentSessionEntry MakeEntryMetadata(const loglib::LogConfiguration &configuration);

    /** @brief The entry that a live source has already and that no open session uses. Empty if there is none. */
    [[nodiscard]] QString FreeEntryOf(const std::optional<loglib::SourceDescriptor> &source) const;

    /** @brief Deletes the file of a session. The caller holds the mutex. */
    void RemoveUuidFileLocked(const QString &uuid) const;

    /**
     * @brief Removes the oldest entries beyond the limit and returns their ids. The caller holds the mutex.
     *
     * Delete their files only after the list is written. A crash in between then leaves files that CleanupOrphanFiles
     * finds, and not entries without a file.
     */
    [[nodiscard]] QStringList EvictLocked(QList<RecentSessionEntry> &entries);

    /**
     * @brief Takes the lock file. The result is null if it was not free in time, and frees it when it is destroyed.
     *
     * Change nothing without it. Writing the list replaces all of its entries, so two programs that write at once
     * would mix them up.
     */
    [[nodiscard]] std::unique_ptr<QLockFile> TakeLockFile(std::chrono::milliseconds timeout);

    const AppSettings &mSettings;
    QDir mSessionsDir;
    std::unique_ptr<IRecentsIndexStorage> mIndexStorage;
    mutable QMutex mMutex;
    bool mPublishingEnabled = true;
    /** @brief How many open sessions are saved under an id. Only the thread of the windows uses it. */
    QHash<QString, int> mHeldUuids;
    /** @brief Set after the first warning about the lock file, so that a lasting problem does not fill the log. */
    std::atomic<bool> mHasWarnedAboutLock{false};
};

/** @brief Keeps the list in the settings of the program. */
class QSettingsRecentsIndexStorage final : public IRecentsIndexStorage
{
public:
    /** @brief Keeps the list in store, which has to outlive the object. */
    explicit QSettingsRecentsIndexStorage(QSettings &store)
        : mStore(store)
    {
    }

    QList<RecentSessionEntry> Read() const override;
    void Write(const QList<RecentSessionEntry> &entries) override;
    std::optional<QString> ReadLastUuid() const override;
    void WriteLastUuid(const std::optional<QString> &uuid) override;
    QStringList ReadOpenSessions() const override;
    void WriteOpenSessions(const QStringList &uuids) override;

private:
    /** @brief Writes the settings to the disk, and warns once if that fails, for example because the disk is full. */
    void Sync(const char *context);

    /** @brief The store with what is saved now, also by another instance of the program. */
    [[nodiscard]] QSettings &Saved() const;

    QSettings &mStore;
    bool mHasWarned = false;
};
