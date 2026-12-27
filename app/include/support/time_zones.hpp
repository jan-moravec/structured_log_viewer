/**
 * @brief Finds the time zone database for the app and loads the zone in which it shows times.
 *
 * The library brings its own database, because not every system has one that it can read. The app looks for it next to
 * the program. It has to be there before the first time is parsed or shown.
 */
#pragma once

#include <loglib/time/time_zone_context.hpp>

namespace logapp
{

/**
 * @brief Loads the database, and logs an error if that fails. Later calls do nothing.
 *
 * Call it before any window or model is created.
 */
[[nodiscard]] bool InitializeTimeZones();

/** @brief Returns the time zone of the system. Logs a warning and returns UTC if there is no database. */
[[nodiscard]] loglib::TimeZoneContext LoadSystemTimeZone();

} // namespace logapp
