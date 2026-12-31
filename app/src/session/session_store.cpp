#include "session/session_store.hpp"

#include "session/input_files.hpp"
#include "session/source_label.hpp"
#include "settings/app_settings.hpp"
#include "support/log_warning.hpp"

#include <QDateTime>
#include <QStringList>
#include <QUuid>
#include <QVariant>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <string>

namespace
{

constexpr auto KIND_FILES = "files";
constexpr auto KIND_FOLLOWED = "followed";
constexpr auto KIND_NETWORK = "network";

/** A null string would be written as NULL, which the columns for texts do not take. */
[[nodiscard]] QString Text(const QString &text)
{
    return text.isNull() ? QStringLiteral("") : text;
}

[[nodiscard]] QString KindText(const std::optional<loglib::SourceDescriptor> &source)
{
    if (source.has_value() && source->kind == loglib::SourceDescriptor::Kind::NetworkStream)
    {
        return QLatin1String(KIND_NETWORK);
    }
    return QLatin1String(source.has_value() && source->follow ? KIND_FOLLOWED : KIND_FILES);
}

[[nodiscard]] RecentSession::Kind KindOf(const QString &text)
{
    if (text == QLatin1String(KIND_NETWORK))
    {
        return RecentSession::Kind::NetworkStream;
    }
    return text == QLatin1String(KIND_FOLLOWED) ? RecentSession::Kind::FollowedFile : RecentSession::Kind::Files;
}

} // namespace

SessionStore::SessionStore(const AppSettings &settings, const QString &path, QObject *parent)
    : QObject(parent), mSettings(settings), mDatabase(path)
{
}

bool SessionStore::Write(std::chrono::milliseconds wait, const std::function<bool()> &work)
{
    const bool isOutermost = !mDatabase.InTransaction();
    const bool done = mDatabase.Transaction(wait, [&] {
        if (!work())
        {
            return false;
        }
        if (isOutermost)
        {
            DeleteUnused();
        }
        return true;
    });
    // Announced when the lock is free again.
    if (isOutermost && std::exchange(mListChanged, false) && done)
    {
        emit recentChanged();
    }
    return done;
}

bool SessionStore::InOneStep(const std::function<bool()> &saves, Patience patience)
{
    return Write(patience == Patience::Short ? SessionDatabase::SHORT_WAIT : SessionDatabase::LONG_WAIT, saves);
}

void SessionStore::DeleteUnused()
{
    QString statement = QStringLiteral(
        "DELETE FROM session WHERE listed_at IS NULL"
        " AND id NOT IN (SELECT session FROM tab WHERE session IS NOT NULL)"
    );
    QVariantList held;
    for (const QString &id : std::as_const(*mHeld))
    {
        held.append(id);
    }
    if (!held.isEmpty())
    {
        statement += QStringLiteral(" AND id NOT IN (%1)")
                         .arg(QStringList(held.size(), QStringLiteral("?")).join(QLatin1Char(',')));
    }
    mDatabase.Run(statement, held);
}

QList<RecentSession> SessionStore::Recent() const
{
    try
    {
        mDatabase.SetWait(SessionDatabase::SHORT_WAIT);
        // The numbers of the columns that the query names last.
        constexpr int LIVE_KEY_COLUMN = 5;
        constexpr int LISTED_AT_COLUMN = 6;
        QSqlQuery query = mDatabase.Run(QStringLiteral(
            "SELECT id, label, path, file_count, kind, live_key, listed_at FROM session"
            " WHERE listed_at IS NOT NULL ORDER BY listed_at DESC"
        ));
        QList<RecentSession> entries;
        while (query.next())
        {
            entries.append({
                .id = query.value(0).toString(),
                .label = query.value(1).toString(),
                .path = query.value(2).toString(),
                .fileCount = query.value(3).toInt(),
                .listedAt = query.value(LISTED_AT_COLUMN).toLongLong(),
                .kind = KindOf(query.value(4).toString()),
                .liveKey = query.value(LIVE_KEY_COLUMN).toString(),
            });
        }
        mLastRecent = std::move(entries);
    }
    catch (const SessionDatabaseError &error)
    {
        logapp::LogWarning() << "Recent sessions could not be read:" << error.what();
    }
    return mLastRecent;
}

qint64 SessionStore::NextPlace() const
{
    // The time, but later than every entry, also if two come within a millisecond or the clock was set back.
    QSqlQuery query = mDatabase.Run(
        QStringLiteral("SELECT MAX(COALESCE((SELECT MAX(listed_at) FROM session), 0) + 1, ?)"),
        {QDateTime::currentMSecsSinceEpoch()}
    );
    query.next();
    return query.value(0).toLongLong();
}

void SessionStore::EnforceLimit()
{
    // The kept ones do not count, so that they push nothing else off the list.
    mDatabase.Run(
        QStringLiteral(
            "UPDATE session SET listed_at = NULL WHERE keep = 0 AND listed_at IS NOT NULL AND id NOT IN"
            " (SELECT id FROM session WHERE keep = 0 AND listed_at IS NOT NULL ORDER BY listed_at DESC LIMIT ?)"
        ),
        {mSettings.MaxRecentSessions()}
    );
}

bool SessionStore::Save(const loglib::LogConfiguration &configuration, SavedSession &session, Listing listing)
{
    return Write(SessionDatabase::LONG_WAIT, [&] {
        const std::optional<loglib::SourceDescriptor> &source = configuration.source;
        const QString liveKey = logapp::LiveKeyOf(source);
        QString id = session.Id();
        if (id.isEmpty() && !liveKey.isEmpty())
        {
            QSqlQuery query = mDatabase.Run(
                QStringLiteral(
                    "SELECT id FROM session WHERE live_key = ? AND listed_at IS NOT NULL ORDER BY listed_at DESC"
                ),
                {liveKey}
            );
            while (id.isEmpty() && query.next())
            {
                if (const QString entry = query.value(0).toString(); !mHeld->contains(entry))
                {
                    id = entry;
                }
            }
        }
        if (id.isEmpty())
        {
            id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        }

        const bool hasLocators = loglib::HasLocators(source);
        mDatabase.Run(
            QStringLiteral(
                "INSERT INTO session (id, configuration, label, path, file_count, kind, live_key, listed_at)"
                " VALUES (?, ?, ?, ?, ?, ?, ?, ?)"
                " ON CONFLICT (id) DO UPDATE SET configuration = excluded.configuration, label = excluded.label,"
                " path = excluded.path, file_count = excluded.file_count, kind = excluded.kind,"
                " live_key = excluded.live_key, listed_at = COALESCE(excluded.listed_at, listed_at),"
                // A tab has this session, so the user has seen it.
                " keep = CASE WHEN excluded.listed_at IS NULL THEN keep ELSE 0 END"
            ),
            {
                id,
                QString::fromStdString(loglib::SerializeConfiguration(configuration, loglib::SaveScope::Full)),
                Text(logapp::LabelOf(source)),
                Text(hasLocators ? QString::fromStdString(MainLocatorOf(*source).path) : QString()),
                hasLocators ? static_cast<int>(source->locators.size()) : 0,
                KindText(source),
                liveKey.isEmpty() ? QVariant() : QVariant(liveKey),
                listing == Listing::MoveToTop ? QVariant(NextPlace()) : QVariant(),
            }
        );
        if (id != session.Id())
        {
            session = SavedSession(mHeld, id);
        }
        if (listing == Listing::MoveToTop)
        {
            EnforceLimit();
            mListChanged = true;
        }
        return true;
    });
}

bool SessionStore::Has(const QString &id) const
{
    try
    {
        return mDatabase.Run(QStringLiteral("SELECT 1 FROM session WHERE id = ?"), {id}).next();
    }
    catch (const SessionDatabaseError &error)
    {
        logapp::LogWarning() << "A saved session could not be looked up:" << error.what();
        return false;
    }
}

std::optional<SessionStore::Opened> SessionStore::Open(const QString &id)
{
    mDatabase.SetWait(SessionDatabase::LONG_WAIT);
    std::string text;
    {
        QSqlQuery query = mDatabase.Run(QStringLiteral("SELECT configuration FROM session WHERE id = ?"), {id});
        if (!query.next())
        {
            return std::nullopt;
        }
        text = query.value(0).toString().toStdString();
    }
    Opened opened{.configuration = loglib::ParseConfiguration(text), .handle = {}};
    if (!mHeld->contains(id))
    {
        opened.handle = SavedSession(mHeld, id);
    }
    // The session opens also if this cannot be written.
    Write(SessionDatabase::SHORT_WAIT, [&] {
        QSqlQuery listed =
            mDatabase.Run(QStringLiteral("SELECT 1 FROM session WHERE id = ? AND listed_at IS NOT NULL"), {id});
        const bool isListed = listed.next();
        listed.finish();
        mDatabase.Run(
            QStringLiteral("UPDATE session SET keep = 0, listed_at = ? WHERE id = ?"),
            {isListed ? QVariant(NextPlace()) : QVariant(), id}
        );
        mListChanged = isListed;
        return true;
    });
    return opened;
}

void SessionStore::Remove(const QString &id)
{
    Write(SessionDatabase::LONG_WAIT, [&] {
        mDatabase.Run(QStringLiteral("UPDATE session SET listed_at = NULL, keep = 0 WHERE id = ?"), {id});
        mListChanged = true;
        return true;
    });
}

void SessionStore::ClearRecent()
{
    Write(SessionDatabase::LONG_WAIT, [&] {
        mDatabase.Run(QStringLiteral("UPDATE session SET listed_at = NULL, keep = 0"));
        mListChanged = true;
        return true;
    });
}

void SessionStore::Keep(const QString &id)
{
    Write(SessionDatabase::LONG_WAIT, [&] {
        mDatabase.Run(
            QStringLiteral("UPDATE session SET keep = 1, listed_at = COALESCE(listed_at, ?) WHERE id = ?"),
            {NextPlace(), id}
        );
        mListChanged = true;
        return true;
    });
}

bool SessionStore::SaveWindows(const std::vector<SavedWindow> &windows)
{
    return Write(SessionDatabase::LONG_WAIT, [&] {
        // The tabs go with their windows.
        mDatabase.Run(QStringLiteral("DELETE FROM window"));
        for (std::size_t i = 0; i < windows.size(); ++i)
        {
            const SavedWindow &window = windows[i];
            const auto position = static_cast<int>(i);
            mDatabase.Run(
                QStringLiteral("INSERT INTO window (position, geometry, dock_state, active_tab) VALUES (?, ?, ?, ?)"),
                {position, window.geometry, window.dockState, window.activeTab}
            );
            for (std::size_t tab = 0; tab < window.tabs.size(); ++tab)
            {
                mDatabase.Run(
                    QStringLiteral(
                        "INSERT INTO tab (window, position, session, title, custom_title)"
                        " VALUES (?, ?, (SELECT id FROM session WHERE id = ?), ?, ?)"
                    ),
                    {
                        position,
                        static_cast<int>(tab),
                        window.tabs[tab].session,
                        Text(window.tabs[tab].title),
                        Text(window.tabs[tab].customTitle),
                    }
                );
            }
        }
        return true;
    });
}

std::vector<SavedWindow> SessionStore::ReadWindows() const
{
    std::vector<SavedWindow> windows;
    QSqlQuery window = mDatabase.Run(
        QStringLiteral("SELECT position, geometry, dock_state, active_tab FROM window ORDER BY position")
    );
    while (window.next())
    {
        SavedWindow saved{
            .geometry = window.value(1).toByteArray(),
            .dockState = window.value(2).toByteArray(),
            .tabs = {},
            .activeTab = window.value(3).toInt(),
        };
        QSqlQuery tab = mDatabase.Run(
            QStringLiteral("SELECT session, title, custom_title FROM tab WHERE window = ? ORDER BY position"),
            {window.value(0)}
        );
        while (tab.next())
        {
            saved.tabs.push_back({
                .session = tab.value(0).toString(),
                .title = tab.value(1).toString(),
                .customTitle = tab.value(2).toString(),
            });
        }
        windows.push_back(std::move(saved));
    }
    return windows;
}

std::optional<SessionStore::Restore> SessionStore::StartRestore()
{
    Restore restore;
    const bool isRecorded = Write(SessionDatabase::LONG_WAIT, [&] {
        QSqlQuery state = mDatabase.Run(QStringLiteral("SELECT restoring FROM state"));
        restore.lastRestoreFailed = state.next() && state.value(0).toBool();
        state.finish();
        if (restore.lastRestoreFailed)
        {
            KeepSessionsOfWindows();
            mDatabase.Run(QStringLiteral("UPDATE state SET restoring = 0"));
        }
        else
        {
            restore.windows = ReadWindows();
            mDatabase.Run(QStringLiteral("UPDATE state SET restoring = ?"), {restore.windows.empty() ? 0 : 1});
        }
        return true;
    });
    if (isRecorded)
    {
        return restore;
    }
    logapp::LogWarning() << "The windows are restored without protection against a crash loop.";
    try
    {
        mDatabase.SetWait(SessionDatabase::LONG_WAIT);
        return Restore{.windows = ReadWindows(), .lastRestoreFailed = false};
    }
    catch (const SessionDatabaseError &error)
    {
        logapp::LogWarning() << "The saved windows could not be read:" << error.what();
        return std::nullopt;
    }
}

bool SessionStore::FinishRestore()
{
    return Write(SessionDatabase::SHORT_WAIT, [&] {
        mDatabase.Run(QStringLiteral("UPDATE state SET restoring = 0"));
        return true;
    });
}

void SessionStore::KeepSessionsOfWindows()
{
    QStringList ids;
    QSqlQuery query = mDatabase.Run(QStringLiteral(
        "SELECT session.id FROM tab JOIN session ON session.id = tab.session WHERE session.listed_at IS NULL"
        " ORDER BY tab.window DESC, tab.position DESC"
    ));
    while (query.next())
    {
        ids.append(query.value(0).toString());
    }
    query.finish();
    // The first tab of the first window ends up at the top.
    for (const QString &id : std::as_const(ids))
    {
        Keep(id);
    }
    mDatabase.Run(QStringLiteral("DELETE FROM window"));
}

bool SessionStore::DropWindows()
{
    return Write(SessionDatabase::LONG_WAIT, [&] {
        KeepSessionsOfWindows();
        mDatabase.Run(QStringLiteral("UPDATE state SET restoring = 0"));
        return true;
    });
}
