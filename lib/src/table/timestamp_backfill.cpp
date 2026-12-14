#include "loglib/table/internal/timestamp_backfill.hpp"

#include "loglib/time/internal/timestamp_parsing.hpp"
#include "loglib/time/internal/timestamp_promotion.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <chrono>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace loglib::internal
{

namespace
{

/** @brief Builds the spec that converts one column. */
internal::TimeColumnSpec MakeBackfillSpec(const KeyIndex &keyIndex, const Column &column)
{
    internal::TimeColumnSpec spec;
    spec.keyIds.reserve(column.keys.size());
    for (const std::string &key : column.keys)
    {
        spec.keyIds.push_back(keyIndex.Find(key));
    }
    spec.formats.reserve(column.parseFormats.size());
    for (const std::string &format : column.parseFormats)
    {
        spec.formats.emplace_back(format);
    }
    return spec;
}

/**
 * @brief Converts the column in every line. When errors is not null, adds one message per line that failed.
 *
 * The lines are already resolved through their own source, so the owned-bytes view passed to PromoteColumn is empty.
 */
void BackfillColumnLoop(
    const KeyIndex &keyIndex,
    const Column &column,
    std::span<LogLine> lines,
    const TimeZoneContext &timeZone,
    std::chrono::system_clock::time_point referenceTime,
    std::vector<std::string> *errors
)
{
    if (lines.empty())
    {
        return;
    }
    const internal::TimeColumnSpec spec = MakeBackfillSpec(keyIndex, column);
    internal::TimeColumnState state;

    TimestampParseScratch scratch;
    for (auto &line : lines)
    {
        if (!internal::PromoteColumn(line, spec, state, timeZone, referenceTime, scratch, std::string_view{}) &&
            errors != nullptr)
        {
            errors->emplace_back(
                fmt::format(
                    "Failed to parse a timestamp for column '{}' from line number {}", column.header, line.LineId()
                )
            );
        }
    }
}

} // namespace

std::vector<std::string> BackfillTimestampColumn(
    const KeyIndex &keyIndex,
    const Column &column,
    std::span<LogLine> lines,
    const TimeZoneContext &timeZone,
    std::chrono::system_clock::time_point referenceTime
)
{
    std::vector<std::string> errors;
    BackfillColumnLoop(keyIndex, column, lines, timeZone, referenceTime, &errors);
    return errors;
}

void BackfillTimestampColumn(
    const KeyIndex &keyIndex,
    const Column &column,
    std::span<LogLine> lines,
    const TimeZoneContext &timeZone,
    std::chrono::system_clock::time_point referenceTime,
    BackfillErrors discardErrors
)
{
    static_cast<void>(discardErrors);
    BackfillColumnLoop(keyIndex, column, lines, timeZone, referenceTime, nullptr);
}

} // namespace loglib::internal
