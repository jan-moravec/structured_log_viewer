/**
 * @brief Loads the time zone data that the tests and benchmarks use.
 *
 * The time code of loglib needs the tzdata folder that the build stages next to the test binaries. These helpers find
 * it and load it once.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/time/time_zone_context.hpp>

#include <chrono>
#include <filesystem>

namespace loglib_test
{

/** @brief Loads the staged tzdata for the time zone code. Call it once before a test that needs zone names. */
void InitializeTimezoneData();

/**
 * @brief The zone that tests and benchmarks use for display, loaded from the staged tzdata on first use.
 *
 * It follows the machine's zone, as the application does.
 */
[[nodiscard]] const loglib::TimeZoneContext &TestTimeZone();

/** @brief The folder of the staged tzdata that the tests load. */
[[nodiscard]] std::filesystem::path FindTestTzdata();

/** @brief A fixed "now" for formats without a year, so the assumed year does not depend on the day of the run. */
[[nodiscard]] inline std::chrono::system_clock::time_point ReferenceNow()
{
    return std::chrono::sys_days{std::chrono::year{2025} / std::chrono::June / 15} + std::chrono::hours{12};
}

} // namespace loglib_test
