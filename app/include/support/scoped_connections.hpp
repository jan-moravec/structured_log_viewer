/**
 * @brief A set of signal connections that end together.
 *
 * The docks and models keep their connections to the current session in such a set, so they can drop them all at once
 * when another session takes its place.
 */
#pragma once

#include <QMetaObject>
#include <QObject>

#include <utility>
#include <vector>

namespace logapp
{

/**
 * @brief Owns connections and disconnects them when it is destroyed or cleared.
 *
 * It can be moved but not copied. A moved-from set is empty.
 */
class ScopedConnections
{
public:
    ScopedConnections() = default;

    ~ScopedConnections()
    {
        Clear();
    }

    ScopedConnections(const ScopedConnections &) = delete;
    ScopedConnections &operator=(const ScopedConnections &) = delete;

    ScopedConnections(ScopedConnections &&other) noexcept
        : mConnections(std::move(other.mConnections))
    {
        other.mConnections.clear();
    }

    /** @brief Disconnects the current connections, then takes those of the other set. */
    ScopedConnections &operator=(ScopedConnections &&other) noexcept
    {
        if (this != &other)
        {
            Clear();
            mConnections = std::move(other.mConnections);
            other.mConnections.clear();
        }
        return *this;
    }

    /** @brief Adds a connection. An invalid one is ignored. */
    void Add(QMetaObject::Connection connection)
    {
        if (connection)
        {
            mConnections.push_back(std::move(connection));
        }
    }

    /** @brief Does the same as Add. */
    ScopedConnections &operator+=(QMetaObject::Connection connection)
    {
        Add(std::move(connection));
        return *this;
    }

    /** @brief Disconnects every connection. The set can be used again afterwards. */
    void Clear() noexcept
    {
        // Move handles aside so re-entrant clearing cannot revisit them.
        std::vector<QMetaObject::Connection> local;
        local.swap(mConnections);
        for (auto &connection : local)
        {
            QObject::disconnect(connection);
        }
    }

    [[nodiscard]] bool Empty() const noexcept
    {
        return mConnections.empty();
    }

    [[nodiscard]] std::size_t Size() const noexcept
    {
        return mConnections.size();
    }

private:
    std::vector<QMetaObject::Connection> mConnections;
};

} // namespace logapp
