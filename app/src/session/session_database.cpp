#include "session/session_database.hpp"

#include "support/log_warning.hpp"

#include <QDir>
#include <QFileInfo>
#include <QSqlDatabase>
#include <QSqlError>
#include <QUuid>
#include <QVariant>

#include <algorithm>
#include <exception>

namespace
{

constexpr auto DRIVER = "QSQLITE";

/** The result codes of SQLite for a file that another program uses, and for a damaged one. */
constexpr int SQLITE_BUSY_CODE = 5;
constexpr int SQLITE_CORRUPT_CODE = 11;
constexpr int SQLITE_NOTADB_CODE = 26;

[[nodiscard]] SessionDatabaseError ErrorOf(const QSqlError &error)
{
    // An extended result code keeps the basic one in its lowest byte.
    constexpr unsigned BASIC_CODE_MASK = 0xFFU;
    return {error.text(), static_cast<int>(error.nativeErrorCode().toUInt() & BASIC_CODE_MASK)};
}

[[nodiscard]] QString NumberedPath(const QFileInfo &first, int number)
{
    if (number == 1)
    {
        return first.filePath();
    }
    return first.dir().filePath(
        QStringLiteral("%1-%2.%3").arg(first.completeBaseName()).arg(number).arg(first.suffix())
    );
}

[[nodiscard]] int HighestNumber(const QFileInfo &first)
{
    const QString prefix = first.completeBaseName() + QLatin1Char('-');
    int highest = 1;
    const QStringList names = first.dir().entryList({prefix + QStringLiteral("*.") + first.suffix()}, QDir::Files);
    for (const QString &name : names)
    {
        highest = std::max(highest, QFileInfo(name).completeBaseName().sliced(prefix.size()).toInt());
    }
    return highest;
}

} // namespace

bool SessionDatabaseError::IsDamage() const noexcept
{
    return mCode == SQLITE_CORRUPT_CODE || mCode == SQLITE_NOTADB_CODE;
}

bool SessionDatabaseError::IsBusy() const noexcept
{
    return mCode == SQLITE_BUSY_CODE;
}

SessionDatabase::SessionDatabase(const QString &path)
    : mConnection(QStringLiteral("sessions-") + QUuid::createUuid().toString(QUuid::WithoutBraces))
{
    const QFileInfo first(path);
    const int number = HighestNumber(first);
    mPath = NumberedPath(first, number);
    if (!QSqlDatabase::isDriverAvailable(QLatin1String(DRIVER)) || !first.dir().mkpath(QStringLiteral(".")))
    {
        logapp::LogWarning() << "Sessions cannot be saved: no SQLite driver, or no folder for" << path;
        return;
    }
    QSqlDatabase::addDatabase(QLatin1String(DRIVER), mConnection);
    if (!Open())
    {
        return;
    }

    bool isDamaged = false;
    try
    {
        QSqlQuery check = Run(QStringLiteral("PRAGMA quick_check"));
        if (check.next())
        {
            isDamaged = check.value(0).toString() != QLatin1String("ok");
        }
        else
        {
            isDamaged = ErrorOf(check.lastError()).IsDamage();
        }
    }
    catch (const SessionDatabaseError &error)
    {
        // A busy file is checked again at the next start.
        logapp::LogWarning() << "The session database could not be checked:" << error.what();
        isDamaged = error.IsDamage();
    }
    if (isDamaged)
    {
        logapp::LogWarning() << "The session database is damaged and stays as it is:" << mPath;
        mDamagedFile = mPath;
        mPath = NumberedPath(first, number + 1);
        if (!Open())
        {
            return;
        }
    }
    // Creates the tables now. A busy file gets them with the first change. Nothing reads the version. Setting it
    // makes SQLite write, also if it is the same, which shows whether that is possible.
    const bool isWritten = Transaction(LONG_WAIT, [this] {
        Run(QStringLiteral("PRAGMA user_version = 1"));
        return true;
    });
    mIsWritable = isWritten || mWasBusy;
}

SessionDatabase::~SessionDatabase()
{
    if (!QSqlDatabase::contains(mConnection))
    {
        return;
    }
    QSqlDatabase::database(mConnection, /*open=*/false).close();
    QSqlDatabase::removeDatabase(mConnection);
}

bool SessionDatabase::Open()
{
    QSqlDatabase database = QSqlDatabase::database(mConnection, /*open=*/false);
    database.close();
    database.setDatabaseName(mPath);
    mIsOpen = database.open();
    if (mIsOpen)
    {
        // SQLite leaves these off. They do not read the file, so they also work for a damaged one.
        QSqlQuery(database).exec(QStringLiteral("PRAGMA foreign_keys = ON"));
        // Otherwise, the paths and filters of a session that the user removed could still be read in the file.
        QSqlQuery(database).exec(QStringLiteral("PRAGMA secure_delete = ON"));
    }
    else
    {
        logapp::LogWarning() << "Sessions cannot be saved:" << mPath << database.lastError().text();
    }
    return mIsOpen;
}

QSqlQuery SessionDatabase::Run(const QString &statement, const QVariantList &values) const
{
    if (!mIsOpen)
    {
        throw SessionDatabaseError(QStringLiteral("The session database is not open."), 0);
    }
    QSqlQuery query(QSqlDatabase::database(mConnection, /*open=*/false));
    query.setForwardOnly(true);
    if (!query.prepare(statement))
    {
        throw ErrorOf(query.lastError());
    }
    for (const QVariant &value : values)
    {
        query.addBindValue(value);
    }
    if (!query.exec())
    {
        throw ErrorOf(query.lastError());
    }
    return query;
}

void SessionDatabase::SetWait(std::chrono::milliseconds wait) const
{
    Run(QStringLiteral("PRAGMA busy_timeout = %1").arg(wait.count()));
}

bool SessionDatabase::Transaction(std::chrono::milliseconds wait, const std::function<bool()> &work)
{
    const auto attempt = [this, &work] {
        try
        {
            return work();
        }
        catch (const SessionDatabaseError &error)
        {
            mWasBusy = error.IsBusy();
            logapp::LogWarning() << "Saving to the session database failed:" << error.what();
            return false;
        }
        catch (const std::exception &error)
        {
            logapp::LogWarning() << "Saving to the session database failed:" << error.what();
            return false;
        }
    };
    if (mIsInTransaction)
    {
        const bool done = attempt();
        mHasFailed = mHasFailed || !done;
        return done;
    }

    mWasBusy = false;
    try
    {
        SetWait(wait);
        // Takes the lock for writing now, so that a change cannot fail half way because another program writes.
        Run(QStringLiteral("BEGIN IMMEDIATE"));
    }
    catch (const SessionDatabaseError &error)
    {
        mWasBusy = error.IsBusy();
        logapp::LogWarning() << "The session database is not available:" << error.what();
        return false;
    }
    mIsInTransaction = true;
    mHasFailed = false;
    bool done = false;
    try
    {
        if (!mHasTables)
        {
            CreateTables();
        }
        if (attempt() && !mHasFailed)
        {
            Run(QStringLiteral("COMMIT"));
            done = true;
        }
    }
    catch (const SessionDatabaseError &error)
    {
        mWasBusy = error.IsBusy();
        logapp::LogWarning() << "Saving to the session database failed:" << error.what();
    }
    mIsInTransaction = false;
    if (done)
    {
        mHasTables = true;
    }
    else
    {
        try
        {
            Run(QStringLiteral("ROLLBACK"));
        }
        catch (const SessionDatabaseError &error)
        {
            // SQLite undoes some failed changes by itself, and then there is nothing left to undo.
            logapp::LogWarning() << "Nothing to undo in the session database:" << error.what();
        }
    }
    return done;
}

void SessionDatabase::CreateTables() const
{
    Run(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS session ("
        " id TEXT PRIMARY KEY,"
        " configuration TEXT NOT NULL,"
        " label TEXT NOT NULL,"
        " path TEXT NOT NULL,"
        " file_count INTEGER NOT NULL,"
        " kind TEXT NOT NULL,"
        " live_key TEXT,"
        " listed_at INTEGER,"
        " keep INTEGER NOT NULL DEFAULT 0)"
    ));
    Run(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS window ("
        " position INTEGER PRIMARY KEY,"
        " geometry BLOB,"
        " dock_state BLOB,"
        " active_tab INTEGER NOT NULL)"
    ));
    Run(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS tab ("
        " window INTEGER NOT NULL REFERENCES window(position) ON DELETE CASCADE,"
        " position INTEGER NOT NULL,"
        " session TEXT REFERENCES session(id),"
        " title TEXT NOT NULL,"
        " custom_title TEXT NOT NULL,"
        " PRIMARY KEY (window, position))"
    ));
    Run(QStringLiteral("CREATE TABLE IF NOT EXISTS state (restoring INTEGER NOT NULL)"));
    Run(QStringLiteral("INSERT INTO state SELECT 0 WHERE NOT EXISTS (SELECT 1 FROM state)"));
}
