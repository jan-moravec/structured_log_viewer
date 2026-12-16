/**
 * @brief Converts timestamp text in a row to real timestamps.
 *
 * A TimeColumnSpec describes one Time column: its key ids and its formats. A TimeColumnState is what one worker
 * remembers about one column: the last successful format and the last text, which let it skip work. The zone for values
 * that name none and the reference time for formats without a year are the same for every column of a parse, so the
 * caller holds them once and passes them to PromoteLineTimestamps, which parses the text with the configured formats
 * and replaces it with a timestamp.
 *
 * This is part of the time module. It needs only LogLine and the timestamp parsing functions, so building the specs
 * from a configuration is left to the callers.
 */
#pragma once

#include "loglib/core/key_index.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/time/internal/timestamp_parsing.hpp"
#include "loglib/time/time_zone_context.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace loglib::internal
{

/**
 * @brief The last timestamp text a worker parsed for a time column and its result. Consecutive lines often share a
 * timestamp, so equal text skips parsing.
 */
struct LastTimestampBytesHit
{
    KeyId keyId = INVALID_KEY_ID;
    std::string bytes;
    TimeStamp parsed;
    bool valid = false;
    /** @brief The offset window last used for a value that names no zone. */
    LocalOffsetWindow offsetWindow;
};

/** @brief A Time column prepared for parsing: its keys as ids and its formats already prepared. */
struct TimeColumnSpec
{
    std::vector<KeyId> keyIds;
    std::vector<TimestampFormat> formats;
};

/** @brief What one worker remembers about one time column: the last format that worked and the last text it parsed. */
struct TimeColumnState
{
    std::optional<LastValidTimestampParse> lastValid;
    LastTimestampBytesHit bytesHit;
};

/**
 * @brief Converts one time column of a line, in place. Returns true if the column was converted.
 *
 * Text that names no zone is read in zone, and now is the reference time for formats without a year.
 */
bool PromoteColumn(
    LogLine &line,
    const TimeColumnSpec &spec,
    TimeColumnState &state,
    const TimeZoneContext &zone,
    std::chrono::system_clock::time_point now,
    TimestampParseScratch &tsScratch,
    std::string_view ownedArena
);

/**
 * @brief Converts the time columns of one line to timestamps, in place. Returns true if at least one column was
 * converted.
 *
 * A line that matches none of the keys and formats is left alone, and LogTable converts it later. ownedArena holds the
 * bytes behind the line's OwnedString values: while parsing a batch it is the batch's staging buffer, and an empty one
 * means the line's source resolves them. states holds one entry for each column.
 */
bool PromoteLineTimestamps(
    LogLine &line,
    std::span<const TimeColumnSpec> timeColumns,
    std::span<TimeColumnState> states,
    const TimeZoneContext &zone,
    std::chrono::system_clock::time_point now,
    TimestampParseScratch &tsScratch,
    std::string_view ownedArena
);

} // namespace loglib::internal
