/**
 * @brief The sessions and windows that the program remembers between runs.
 *
 * SessionStore keeps the recent sessions, the saved tabs and the saved windows in one SQLite database, which all
 * running programs share. A session stays in it as long as Recent Sessions lists it, a saved window has it, or a tab of
 * this program has it open. Every change removes the others.
 *
 * Application owns the only instance and hands it to every window.
 */
#pragma once

#include "session/saved_window.hpp"
#include "session/session_database.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QList>
#include <QObject>
#include <QSet>
#include <QString>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace logapp
{

class AppSettings;

/**
 * @brief Held by the tab that has a saved session open, so that no other tab saves under its id.
 *
 * It can be moved but not copied. The id is free again when the handle is destroyed.
 */
class SavedSession
{
public:
    /** @brief A handle without a session. */
    SavedSession() = default;
    ~SavedSession()
    {
        Release();
    }

    SavedSession(const SavedSession &) = delete;
    SavedSession &operator=(const SavedSession &) = delete;

    SavedSession(SavedSession &&other) noexcept
        : mHeld(std::exchange(other.mHeld, nullptr)), mId(std::exchange(other.mId, {}))
    {
    }

    SavedSession &operator=(SavedSession &&other) noexcept
    {
        if (this != &other)
        {
            Release();
            mHeld = std::exchange(other.mHeld, nullptr);
            mId = std::exchange(other.mId, {});
        }
        return *this;
    }

    /** @brief The id of the session, or an empty string. */
    [[nodiscard]] const QString &Id() const noexcept
    {
        return mId;
    }

    [[nodiscard]] bool IsEmpty() const noexcept
    {
        return mId.isEmpty();
    }

private:
    friend class SessionStore;

    SavedSession(std::shared_ptr<QSet<QString>> held, const QString &id)
        : mHeld(std::move(held)), mId(id)
    {
        mHeld->insert(id);
    }

    void Release() noexcept
    {
        if (mHeld != nullptr)
        {
            mHeld->remove(mId);
        }
    }

    /** @brief The ids that the tabs of this program have. Shared, so that a handle may outlive the store. */
    std::shared_ptr<QSet<QString>> mHeld;
    QString mId;
};

/** @brief Saves, lists, opens and removes sessions, and keeps the windows. */
class SessionStore : public QObject
{
    Q_OBJECT

public:
    /** @brief Whether saving a session changes its place in Recent Sessions. */
    enum class Listing : std::uint8_t
    {
        Unchanged,
        /** @brief Adds it to the list if needed. */
        MoveToTop,
    };

    /** @brief How long a change waits while another program writes. */
    enum class Patience : std::uint8_t
    {
        /** @brief For a change that is tried again later. */
        Short,
        Long,
    };

    struct Opened
    {
        loglib::LogConfiguration configuration;
        /** @brief Empty if another tab has the session. The new tab then saves under an id of its own. */
        SavedSession handle;
    };

    struct Restore
    {
        std::vector<SavedWindow> windows;
        /** @brief The last restore did not finish. The windows are empty, and their sessions are in the list. */
        bool lastRestoreFailed = false;
    };

    /**
     * @brief Opens the database.
     *
     * @param settings Tells how many sessions Recent Sessions keeps. Not owned, and must outlive this object.
     * @param path The file of the database, see SessionDatabase.
     */
    SessionStore(const AppSettings &settings, const QString &path, QObject *parent = nullptr);
    ~SessionStore() override = default;

    Q_DISABLE_COPY_MOVE(SessionStore)

    /** @brief False if nothing can be saved, for example because the driver is missing or the folder is read-only. */
    [[nodiscard]] bool IsAvailable() const noexcept
    {
        return mDatabase.IsWritable();
    }

    /** @brief The damaged database that was left alone at the start. Empty if there was none. */
    [[nodiscard]] const QString &DamagedDatabase() const noexcept
    {
        return mDatabase.DamagedFile();
    }

    /** @brief The path of the database that is used. */
    [[nodiscard]] const QString &DatabasePath() const noexcept
    {
        return mDatabase.Path();
    }

    /**
     * @brief The recent sessions, starting with the newest.
     *
     * If the database cannot be read at the moment, it gives the list that it read last.
     */
    [[nodiscard]] QList<RecentSession> Recent() const;

    /**
     * @brief Saves a session.
     *
     * An empty handle gets an id. A followed file or an address takes over the listed entry that it has already, unless
     * a tab uses that one.
     *
     * @return Whether the session is saved. Inside InOneStep, it is only if that succeeds.
     */
    [[nodiscard]] bool Save(const loglib::LogConfiguration &configuration, SavedSession &session, Listing listing);

    /** @brief Whether the database has a session with this id. Another program can have removed it. */
    [[nodiscard]] bool Has(const QString &id) const;

    /**
     * @brief Reads a saved session for a tab. A listed one moves to the top.
     *
     * @return Nothing if there is no such session.
     * @throws SessionDatabaseError if the database cannot be read.
     * @throws std::exception if the session cannot be parsed.
     */
    [[nodiscard]] std::optional<Opened> Open(const QString &id);

    /** @brief Takes a session off the list. */
    void Remove(const QString &id);

    /** @brief Takes all sessions off the list. */
    void ClearRecent();

    /** @brief Lists a session that the user could otherwise lose, and keeps it there until it is opened. */
    void Keep(const QString &id);

    /** @brief Replaces the saved windows. A tab whose session is gone is saved without one. */
    bool SaveWindows(const std::vector<SavedWindow> &windows);

    /** @brief Runs several saves in one transaction, so that all of them are written or none. */
    bool InOneStep(const std::function<bool()> &saves, Patience patience = Patience::Long);

    /**
     * @brief Hands out the saved windows and records that they are being restored.
     *
     * Call FinishRestore when their tabs have loaded. If the program ends before that, the next call gives no windows,
     * so that a session that ends the program is not restored again at every start. If this cannot be recorded, the
     * windows are restored without that protection.
     *
     * @return Nothing if the windows cannot be read.
     */
    [[nodiscard]] std::optional<Restore> StartRestore();

    /** @brief Records that the restore is done. Returns whether that was written. */
    bool FinishRestore();

    /**
     * @brief Removes the saved windows for a start that does not restore them.
     *
     * Their sessions that are not listed go to Recent Sessions and stay there until they are opened.
     *
     * @return Whether that was written.
     */
    [[nodiscard]] bool DropWindows();

signals:
    /** @brief The list of recent sessions changed. */
    void recentChanged();

private:
    /** @brief Runs a change in a transaction, and removes what is not used any more. */
    bool Write(std::chrono::milliseconds wait, const std::function<bool()> &work);

    void DeleteUnused();
    void EnforceLimit();
    void KeepSessionsOfWindows();

    /** @brief The place for the next session at the top of the list. */
    [[nodiscard]] qint64 NextPlace() const;

    [[nodiscard]] std::vector<SavedWindow> ReadWindows() const;

    const AppSettings &mSettings;
    mutable SessionDatabase mDatabase;
    std::shared_ptr<QSet<QString>> mHeld = std::make_shared<QSet<QString>>();
    mutable QList<RecentSession> mLastRecent;
    bool mListChanged = false;
};

} // namespace logapp
