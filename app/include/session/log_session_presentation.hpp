/**
 * @brief Small types that describe a session to the rest of the app.
 *
 * They are plain values without Qt widgets or models. LogSession stores them, and the window reads them.
 */
#pragma once

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/row_batch.hpp>

#include <QString>

#include <atomic>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace logapp
{

/**
 * @brief Tells sessions apart while the program runs.
 *
 * It is not saved. The id that finds a session again after a restart is the one that SessionStore gives it.
 */
class SessionInstanceId
{
public:
    using Value = std::uint64_t;

    /** @brief Stands for no session. */
    SessionInstanceId() = default;

    /** @brief Wraps a number, where zero stands for no session. */
    constexpr explicit SessionInstanceId(Value value) noexcept
        : mValue(value)
    {
    }

    [[nodiscard]] constexpr Value value() const noexcept
    {
        return mValue;
    }

    /** @brief Whether this stands for a session. */
    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        return mValue != 0;
    }

    friend constexpr bool operator==(SessionInstanceId lhs, SessionInstanceId rhs) noexcept = default;

    friend constexpr auto operator<=>(SessionInstanceId lhs, SessionInstanceId rhs) noexcept = default;

    /** @brief Gives an identity that no session had before. Safe to call from any thread. */
    [[nodiscard]] static SessionInstanceId Next() noexcept
    {
        // Zero stands for no session.
        static std::atomic<Value> counter{0};
        return SessionInstanceId{counter.fetch_add(1, std::memory_order_relaxed) + 1};
    }

private:
    Value mValue = 0;
};

/** @brief What has to happen before a session is closed or replaced. */
enum class SessionCloseDecision : std::uint8_t
{
    /** @brief There is nothing to save. */
    Silent,
    /** @brief The session is saved without asking, because its files can be opened again. */
    Autosave,
    /** @brief The user has to choose between saving, discarding and keeping the tab open. */
    Prompt,
};

/** @brief Wraps plain messages as errors without a line, for failures that do not belong to a parsed line. */
[[nodiscard]] inline std::vector<loglib::ParseError> MessagesAsParseErrors(const std::vector<std::string> &messages)
{
    std::vector<loglib::ParseError> errors;
    errors.reserve(messages.size());
    for (const std::string &message : messages)
    {
        errors.push_back(loglib::ParseError{.message = message});
    }
    return errors;
}

} // namespace logapp
