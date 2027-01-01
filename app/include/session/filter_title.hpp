/**
 * @brief The text that stands for a filter in menus and tooltips.
 *
 * A filter has no name, so the app shows what it looks for, such as the values that it lets through or the ends of its
 * range. The menus of the window and the tooltip of the column header use the same text, so the user can match them.
 */
#pragma once

#include <QString>

namespace loglib
{
struct FilterCondition;
class TimeZoneContext;
} // namespace loglib

namespace logapp
{

struct SessionFilter;

/**
 * @brief Returns what a filter looks for, without the column.
 *
 * An end that is not set is shown as "any" for a time and as infinity for a number. A condition that lacks its values
 * gives "(unset)", so that a damaged configuration can be recognized in the menu.
 */
[[nodiscard]] QString FilterTitle(const loglib::FilterCondition &condition, const loglib::TimeZoneContext &timeZone);

/** @brief Returns what a filter of the Filters menu looks for. A filter that hides its matches starts with "not". */
[[nodiscard]] QString FilterTitle(const SessionFilter &filter, const loglib::TimeZoneContext &timeZone);

} // namespace logapp
