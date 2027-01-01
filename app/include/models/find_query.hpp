/**
 * @brief What the user searches for in the rows of a log.
 *
 * The find bar creates a FindQuery and the session of a tab keeps it, so that the search returns with the tab. A
 * FindMatcher is made from it to compare texts. It knows nothing about models or widgets.
 */
#pragma once

#include <QMetaType>
#include <QString>

#include <cstdint>

namespace logapp
{

/** @brief How the text of a search is read. */
enum class FindMode : std::uint8_t
{
    /** @brief A cell matches if it contains the text. */
    Text,
    /** @brief The text describes a whole cell. A star stands for any characters and a question mark for one. */
    Wildcard,
    /** @brief The text is a regular expression that has to match somewhere in the cell. */
    Regex,
};

/** @brief The text of a search with its options. */
struct FindQuery
{
    QString text;
    FindMode mode = FindMode::Text;
    bool caseSensitive = false;

    friend bool operator==(const FindQuery &, const FindQuery &) = default;
};

} // namespace logapp

Q_DECLARE_METATYPE(logapp::FindQuery)
