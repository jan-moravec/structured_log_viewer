/**
 * @brief Compares the text of cells with a search.
 *
 * A search reads every cell of a log, so the pattern is compiled only once. LogFilterModel uses a FindMatcher to find
 * rows and LogCellDelegate uses one to mark the text that was found. The find bar asks it whether a pattern can be used
 * at all.
 */
#pragma once

#include "models/find_query.hpp"

#include <QRegularExpression>
#include <QString>
#include <QStringMatcher>

#include <optional>

namespace logapp
{

/** @brief A search that is ready to be compared with texts. */
class FindMatcher
{
public:
    /** @brief Where a match is in a text. The length can be zero for a regular expression. */
    struct Span
    {
        qsizetype start = 0;
        qsizetype length = 0;

        friend bool operator==(const Span &, const Span &) = default;
    };

    /** @brief Creates a matcher for an empty search, which matches nothing. */
    FindMatcher() = default;

    explicit FindMatcher(const FindQuery &query);

    /** @brief Whether there is nothing to search for. */
    [[nodiscard]] bool IsEmpty() const noexcept
    {
        return mIsEmpty;
    }

    /** @brief Whether the pattern can be used. One that cannot be used matches nothing. */
    [[nodiscard]] bool IsValid() const;

    /** @brief Says what is wrong with the pattern. Empty if it can be used. */
    [[nodiscard]] QString ErrorText() const;

    [[nodiscard]] bool Matches(const QString &text) const;

    /** @brief Returns the first match in a text that starts at a position or after it. */
    [[nodiscard]] std::optional<Span> FirstMatch(const QString &text, qsizetype from = 0) const;

private:
    bool mIsEmpty = true;
    /** @brief Set for the modes that have a pattern. */
    std::optional<QRegularExpression> mPattern;
    /** @brief The plain text, if there is no pattern. */
    QStringMatcher mText;
};

} // namespace logapp
