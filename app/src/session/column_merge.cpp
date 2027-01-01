#include "session/column_merge.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/core/key_index.hpp>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <unordered_set>
#include <utility>

namespace logapp
{

std::vector<loglib::Column> MergeColumns(
    std::vector<loglib::Column> configuration, const std::vector<loglib::Column> &shown, const loglib::KeyIndex &logKeys
)
{
    const auto isInLog = [&logKeys](const loglib::Column &column) {
        return std::ranges::any_of(column.keys, [&logKeys](const std::string &key) {
            return logKeys.Find(key) != loglib::INVALID_KEY_ID;
        });
    };

    std::unordered_set<std::string> used;
    for (const loglib::Column &column : configuration)
    {
        used.insert(column.keys.begin(), column.keys.end());
    }

    std::vector<loglib::Column> merged;
    std::vector<loglib::Column> absent;
    for (loglib::Column &column : configuration)
    {
        (isInLog(column) ? merged : absent).push_back(std::move(column));
    }

    // Columns without rows come from an earlier configuration. They go to the end.
    std::vector<loglib::Column> empty;
    for (const loglib::Column &column : shown)
    {
        const bool isNamed =
            std::ranges::any_of(column.keys, [&used](const std::string &key) { return used.contains(key); });
        if (!isNamed)
        {
            (isInLog(column) ? merged : empty).push_back(column);
            used.insert(column.keys.begin(), column.keys.end());
        }
    }

    // A column of the table can have keys that the configuration names only in part.
    std::vector<std::string> missing;
    for (std::size_t id = 0; id < logKeys.Size(); ++id)
    {
        std::string key(logKeys.KeyOf(static_cast<loglib::KeyId>(id)));
        if (!used.contains(key))
        {
            missing.push_back(std::move(key));
        }
    }
    loglib::ColumnLayout added;
    added.AppendKeys(missing);

    std::ranges::copy(added.Columns(), std::back_inserter(merged));
    std::ranges::move(absent, std::back_inserter(merged));
    std::ranges::move(empty, std::back_inserter(merged));
    return merged;
}

} // namespace logapp
