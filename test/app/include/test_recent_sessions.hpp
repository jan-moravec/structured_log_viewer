/**
 * @brief A list of recent sessions that is only in memory, for tests.
 *
 * SessionHistoryManager keeps its list in the settings of the program. With this storage, every test starts with an
 * empty list, and tests that run at the same time do not disturb each other.
 */
#pragma once

#include "session/session_history_manager.hpp"

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace apptest_support
{

/** @brief Forgets everything when it is destroyed. */
class InMemoryRecentsIndexStorage final : public IRecentsIndexStorage
{
public:
    QList<RecentSessionEntry> Read() const override
    {
        return mEntries;
    }

    void Write(const QList<RecentSessionEntry> &entries) override
    {
        mEntries = entries;
    }

    std::optional<QString> ReadLastUuid() const override
    {
        return mLastUuid;
    }

    void WriteLastUuid(const std::optional<QString> &uuid) override
    {
        mLastUuid = uuid;
    }

    QStringList ReadOpenSessions() const override
    {
        return mOpenSessions;
    }

    void WriteOpenSessions(const QStringList &uuids) override
    {
        mOpenSessions = uuids;
    }

private:
    QList<RecentSessionEntry> mEntries;
    std::optional<QString> mLastUuid;
    QStringList mOpenSessions;
};

} // namespace apptest_support
