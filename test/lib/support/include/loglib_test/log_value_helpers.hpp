/**
 * @brief Helpers for making, comparing and copying the values that tests expect.
 *
 * The library reads values through AsStringView and AsEpochMicroseconds. These helpers are only for assertions: they
 * tell whether a value holds text, copy a value so that it no longer points into a source, and compare two values while
 * treating text held as a string and as a string_view as equal. UtcMicros gives the number a parsed timestamp is
 * expected to hold.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include "loglib/core/log_value.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

namespace loglib_test
{

/** @brief True if the value holds text, as a string or as a string_view. */
[[nodiscard]] inline bool HoldsString(const loglib::LogValue &value)
{
    return std::holds_alternative<std::string_view>(value) || std::holds_alternative<std::string>(value);
}

/** @brief Copies a string_view into a string and returns every other alternative unchanged. */
[[nodiscard]] inline loglib::LogValue ToOwnedLogValue(const loglib::LogValue &value)
{
    if (const auto *view = std::get_if<std::string_view>(&value))
    {
        return std::string(*view);
    }
    return value;
}

/** @brief Treats string_view and string alternatives as equal when their bytes match. */
[[nodiscard]] inline bool LogValueEquivalent(const loglib::LogValue &lhs, const loglib::LogValue &rhs)
{
    const auto lhsString = loglib::AsStringView(lhs);
    const auto rhsString = loglib::AsStringView(rhs);
    if (lhsString.has_value() || rhsString.has_value())
    {
        return lhsString.has_value() && rhsString.has_value() && *lhsString == *rhsString;
    }
    return lhs == rhs;
}

/** @brief Microseconds since the epoch of a wall-clock time read as UTC. */
[[nodiscard]] inline std::int64_t UtcMicros(
    int year, unsigned month, unsigned day, int hour, int minute, int second, int micros = 0
)
{
    const auto days =
        std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}};
    const auto total = std::chrono::duration_cast<std::chrono::microseconds>(days.time_since_epoch()) +
                       std::chrono::hours{hour} + std::chrono::minutes{minute} + std::chrono::seconds{second} +
                       std::chrono::microseconds{micros};
    return total.count();
}

} // namespace loglib_test
