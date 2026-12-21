/**
 * @brief Makes deterministic random log records for the tests, the benchmarks and the log generator tool.
 *
 * Fixtures must be the same on every run, so every generator takes a seed and gives the same records for the same seed.
 * A TimestampPolicy decides whether the time stamps come from the wall clock or from a fixed base time. The records
 * are format-independent. log_format.hpp turns them into text.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <test_common/log_record.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <vector>

namespace test_common
{

/** @brief Returns a fresh seed from the system random device. Print it so a failing run can be repeated. */
std::uint32_t MakeRandomSeed();

/**
 * @brief Controls how the timestamp of each generated record is set.
 *
 * Without a base time every record gets the wall-clock reading, which gives the log generator tool realistic times.
 * With a base time the timestamp of line i is the base time plus i times the interval. Benchmarks use that so a fixed
 * seed gives byte-identical records across runs and across formats.
 */
struct TimestampPolicy
{
    /** @brief The time of the first line. Unset means the wall clock. */
    std::optional<std::chrono::system_clock::time_point> baseTime;
    /** @brief The time between two lines when a base time is set. */
    std::chrono::milliseconds interval{1};
};

/** @brief Makes count random records with a timestamp, level, message and component, from a random seed. */
std::vector<LogRecord> GenerateRandomLogRecords(std::size_t count);

/** @brief Makes count random records with a timestamp, level, message and component, from the given seed. */
std::vector<LogRecord> GenerateRandomLogRecords(
    std::size_t count, std::uint32_t seed, const TimestampPolicy &timestamps = {}
);

/** @brief Makes count wide records of columnCount columns with mixed value types, from a random seed. */
std::vector<LogRecord> GenerateWideLogRecords(std::size_t count, std::size_t columnCount = 30);

/** @brief Makes count wide records of columnCount columns with mixed value types, from the given seed. */
std::vector<LogRecord> GenerateWideLogRecords(
    std::size_t count, std::size_t columnCount, std::uint32_t seed, const TimestampPolicy &timestamps = {}
);

/**
 * @brief Makes one record for a streaming producer.
 *
 * Calling this in a loop gives the same records as GenerateRandomLogRecords with the same seed, apart from the state
 * of the random generator.
 */
LogRecord GenerateRandomLogRecord(std::mt19937 &rng, std::size_t lineIndex, const TimestampPolicy &timestamps = {});

} // namespace test_common
