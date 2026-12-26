/**
 * @brief Writes sizes and durations the way people read them, such as 1.5 MiB or 2m 5s.
 *
 * The messages about opening and exporting files use these. The numbers do not follow the language of the system,
 * because the messages around them are in English.
 */
#pragma once

#include <QString>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace logapp
{

/** @brief Writes a number of bytes with a binary unit. One KiB has 1024 bytes. */
[[nodiscard]] inline QString ReadableBytes(std::int64_t bytes)
{
    constexpr std::array UNITS{"KiB", "MiB", "GiB", "TiB"};
    constexpr double SCALE = 1024.0;
    if (static_cast<double>(bytes) < SCALE)
    {
        return QStringLiteral("%1 B").arg(bytes);
    }
    double value = static_cast<double>(bytes) / SCALE;
    std::size_t unit = 0;
    while (value >= SCALE && unit + 1 < UNITS.size())
    {
        value /= SCALE;
        ++unit;
    }
    return QStringLiteral("%1 %2").arg(value, 0, 'f', 1).arg(QLatin1String(UNITS[unit]));
}

/** @brief Writes a duration in milliseconds, seconds, or minutes and seconds, whichever fits. */
[[nodiscard]] inline QString ReadableDuration(std::chrono::steady_clock::duration duration)
{
    constexpr std::int64_t MS_PER_SECOND = 1000;
    constexpr std::int64_t MS_PER_MINUTE = 60 * MS_PER_SECOND;
    const std::int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
    if (ms < MS_PER_SECOND)
    {
        return QStringLiteral("%1 ms").arg(ms);
    }
    if (ms < MS_PER_MINUTE)
    {
        return QStringLiteral("%1 s").arg(static_cast<double>(ms) / static_cast<double>(MS_PER_SECOND), 0, 'f', 1);
    }
    return QStringLiteral("%1m %2s").arg(ms / MS_PER_MINUTE).arg((ms % MS_PER_MINUTE) / MS_PER_SECOND);
}

} // namespace logapp
