/**
 * @brief Parses timestamp columns after the rows already exist.
 *
 * When a column becomes a time column after its rows were parsed, for example because the user changed its type, its
 * text has to be parsed and replaced by timestamps. BackfillTimestampColumn does that for one column over a range of
 * rows. LogTable calls it for the columns the parser did not convert.
 *
 * This is part of the table module.
 */
#pragma once

#include "loglib/config/column.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/time/time_zone_context.hpp"

#include <chrono>
#include <span>

namespace loglib::internal
{

/**
 * @brief Converts the text of one time column into timestamps, in place.
 *
 * The column must have type Type::Time. keyIds are the ids of its keys, in the order of the column, with INVALID_KEY_ID
 * for a key that is not interned yet. Pass a sub-span of the rows to convert only a slice, for example the rows of a
 * streamed batch. Text without an offset is read in timeZone, and a format without a year takes it from referenceTime.
 * A value that does not parse stays as it is, which is not an error.
 */
void BackfillTimestampColumn(
    std::span<const KeyId> keyIds,
    const Column &column,
    std::span<LogLine> lines,
    const TimeZoneContext &timeZone,
    std::chrono::system_clock::time_point referenceTime
);

} // namespace loglib::internal
