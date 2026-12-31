/**
 * @brief How a source is named and recognized.
 *
 * Tabs, Recent Sessions and SessionStore name a source the same way with these functions.
 */
#pragma once

#include <loglib/config/source_descriptor.hpp>

#include <QString>

#include <optional>

namespace logapp
{

/**
 * @brief The automatic name of a source.
 *
 * It is the file name, with the number of further files if there are any. A followed file is named without its rotated
 * files, and a stream by its address.
 */
[[nodiscard]] QString LabelOf(const std::optional<loglib::SourceDescriptor> &source);

/**
 * @brief Identifies a followed file or an address, see RecentSession::liveKey. Empty for anything else.
 */
[[nodiscard]] QString LiveKeyOf(const std::optional<loglib::SourceDescriptor> &source);

} // namespace logapp
