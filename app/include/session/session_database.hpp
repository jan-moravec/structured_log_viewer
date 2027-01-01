/**
 * @brief The SQLite file in which the sessions are kept.
 *
 * SessionDatabase opens the file, creates the tables and runs statements and transactions. A damaged file is left as it
 * is, and a new one with the next number takes its place. SessionStore decides what is in the tables.
 *
 * Only this unit knows the connection of Qt SQL. All calls have to come from the thread that created the object.
 */
#pragma once

#include <QSqlQuery>
#include <QString>
#include <QVariantList>
#include <QtGlobal>

#include <chrono>
#include <functional>
#include <stdexcept>

namespace logapp
{

/** @brief A statement that the database did not run. */
class SessionDatabaseError : public std::runtime_error
{
public:
    SessionDatabaseError(const QString &message, int code)
        : std::runtime_error(message.toStdString()), mCode(code)
    {
    }

    /** @brief Whether the file is damaged or is no database, and not only busy or unreadable at the moment. */
    [[nodiscard]] bool IsDamage() const noexcept;

    /** @brief Whether another program used the file, so that a later try can work. */
    [[nodiscard]] bool IsBusy() const noexcept;

private:
    int mCode;
};

/** @brief One connection to the database of the sessions. */
class SessionDatabase
{
public:
    /** @brief How long to wait for another program that writes, if there is a later try. */
    static constexpr std::chrono::milliseconds SHORT_WAIT{250};

    /** @brief How long to wait if losing the change would be worse than a window that does not react. */
    static constexpr std::chrono::milliseconds LONG_WAIT{5000};

    /**
     * @brief Opens the newest database of this name.
     *
     * @param path The path of the first file. Later ones have a number before the extension.
     */
    explicit SessionDatabase(const QString &path);
    ~SessionDatabase();

    Q_DISABLE_COPY_MOVE(SessionDatabase)

    /** @brief False if there is no driver or the file cannot be opened. Then nothing can be read or written. */
    [[nodiscard]] bool IsOpen() const noexcept
    {
        return mIsOpen;
    }

    /**
     * @brief False if nothing can be saved, because the file is not open, or because it or its folder is read-only.
     *
     * This is found out once, when the object is created. A file that is only busy counts as writable.
     */
    [[nodiscard]] bool IsWritable() const noexcept
    {
        return mIsWritable;
    }

    /** @brief The path of the file that is used. */
    [[nodiscard]] const QString &Path() const noexcept
    {
        return mPath;
    }

    /** @brief The damaged file that was left alone when this object was created. Empty if there was none. */
    [[nodiscard]] const QString &DamagedFile() const noexcept
    {
        return mDamagedFile;
    }

    /**
     * @brief Runs one statement, with its values in the order of the question marks.
     *
     * @throws SessionDatabaseError if it did not work.
     */
    QSqlQuery Run(const QString &statement, const QVariantList &values = {}) const;

    /** @brief Sets how long the statements that follow wait for another program that writes. */
    void SetWait(std::chrono::milliseconds wait) const;

    /**
     * @brief Runs a function in one transaction, so that all of its changes are written or none.
     *
     * A call inside the function joins the transaction of the outer call, which is undone if any part fails.
     *
     * @param work Returns false to undo the changes. An exception does the same.
     * @return Whether the changes are written, or for an inner call whether its part worked.
     */
    bool Transaction(std::chrono::milliseconds wait, const std::function<bool()> &work);

    [[nodiscard]] bool InTransaction() const noexcept
    {
        return mIsInTransaction;
    }

private:
    /** @brief Opens the file of mPath. Returns false if that is not possible. */
    bool Open();

    void CreateTables() const;

    QString mConnection;
    QString mPath;
    QString mDamagedFile;
    bool mIsOpen = false;
    bool mIsWritable = false;
    bool mHasTables = false;
    bool mIsInTransaction = false;
    /** @brief A part of the running transaction failed, so it must not be committed. */
    bool mHasFailed = false;
    /** @brief The last transaction failed only because another program used the file. */
    bool mWasBusy = false;
};

} // namespace logapp
