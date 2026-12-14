#include "loglib/table/internal/timestamp_backfill.hpp"

#include "loglib/time/internal/timestamp_parsing.hpp"
#include "loglib/time/internal/timestamp_promotion.hpp"

#include <chrono>
#include <string>
#include <string_view>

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

} // namespace

void BackfillTimestampColumn(
    const KeyIndex &keyIndex,
    const Column &column,
    std::span<LogLine> lines,
    const TimeZoneContext &timeZone,
    std::chrono::system_clock::time_point referenceTime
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
        // The lines are already resolved through their own source, so the owned-bytes view is empty.
        internal::PromoteColumn(line, spec, state, timeZone, referenceTime, scratch, std::string_view{});
    }
}

} // namespace loglib::internal
