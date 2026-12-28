/**
 * @brief Finds the name that somebody most likely meant when a name does not exist.
 *
 * The advanced filter uses it for a column that the log does not have.
 */
#pragma once

#include <QString>
#include <QStringList>

namespace logapp
{

/**
 * @brief Returns the name that needs the fewest changes to become the given one, or nothing if none is close.
 *
 * A change adds, removes or replaces one letter. At most two are allowed, and fewer than the name has letters. Upper
 * and lower case count as the same. Of names that are equally close, the first is returned.
 */
[[nodiscard]] QString FindSimilarName(const QString &name, const QStringList &names);

} // namespace logapp
