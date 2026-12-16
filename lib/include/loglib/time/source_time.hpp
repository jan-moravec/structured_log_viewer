/**
 * @brief How time text in a log is read when it names no zone or no year.
 *
 * Many logs write times without a zone, such as 2024-05-01 12:30:45, or without a year, such as the RFC 3164 syslog
 * header. SourceTimeSettings holds the two things needed to read them: the zone the text was written in and the clock
 * that gives the reference time for a missing year. Parsers and tables take the same value, so the rows a parser
 * converts and the rows a table converts agree.
 *
 * This is part of the time module.
 */
#pragma once

#include "loglib/time/time_zone_context.hpp"

#include <chrono>
#include <functional>

namespace loglib
{

/** @brief The source of the reference time for time formats that carry no year. */
using Clock = std::function<std::chrono::system_clock::time_point()>;

/**
 * @brief The zone and the clock used to read time text that names no zone or no year.
 *
 * The owner decides when the clock is read, and documents it. A file parse reads it once when it starts, so every line
 * of one file gets the same year. A live stream reads it once per batch.
 */
struct SourceTimeSettings
{
    /** @brief The zone in which time text without an offset was written. UTC unless set. */
    TimeZoneContext zone;

    /** @brief Read for the reference time. Empty means the system clock. */
    Clock clock;

    /** @brief Reads the clock when there is one, and otherwise the system clock. */
    [[nodiscard]] std::chrono::system_clock::time_point Now() const
    {
        return clock ? clock() : std::chrono::system_clock::now();
    }
};

/** @brief A clock that always returns the same time, for tests and for parses that must agree with a table. */
[[nodiscard]] inline Clock FixedClock(std::chrono::system_clock::time_point now)
{
    return [now] { return now; };
}

} // namespace loglib
