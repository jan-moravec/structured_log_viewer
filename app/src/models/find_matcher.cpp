#include "models/find_matcher.hpp"

#include <QRegularExpressionMatch>

namespace logapp
{

FindMatcher::FindMatcher(const FindQuery &query)
    : mIsEmpty(query.text.isEmpty())
{
    if (mIsEmpty)
    {
        return;
    }
    if (query.mode == FindMode::Text)
    {
        mText = QStringMatcher(query.text, query.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive);
        return;
    }
    // The text of a cell is not a path, so a star also stands for slashes, as it does in the filters.
    const QString pattern =
        query.mode == FindMode::Wildcard
            ? QRegularExpression::wildcardToRegularExpression(query.text, QRegularExpression::NonPathWildcardConversion)
            : query.text;
    mPattern.emplace(
        pattern, query.caseSensitive ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption
    );
}

bool FindMatcher::IsValid() const
{
    return !mPattern.has_value() || mPattern->isValid();
}

QString FindMatcher::ErrorText() const
{
    return mPattern.has_value() && !mPattern->isValid() ? mPattern->errorString() : QString();
}

bool FindMatcher::Matches(const QString &text) const
{
    return FirstMatch(text).has_value();
}

std::optional<FindMatcher::Span> FindMatcher::FirstMatch(const QString &text, qsizetype from) const
{
    // Matching with an invalid expression writes a warning every time.
    if (mIsEmpty || !IsValid() || from > text.size())
    {
        return std::nullopt;
    }
    if (!mPattern.has_value())
    {
        const qsizetype start = mText.indexIn(text, from);
        return start >= 0 ? std::optional(Span{.start = start, .length = mText.pattern().size()}) : std::nullopt;
    }
    // An expression cannot start between the two halves of a character such as an emoji.
    if (from > 0 && from < text.size() && text[from].isLowSurrogate() && text[from - 1].isHighSurrogate())
    {
        ++from;
    }
    const QRegularExpressionMatch match = mPattern->match(text, from);
    return match.hasMatch() ? std::optional(Span{.start = match.capturedStart(), .length = match.capturedLength()})
                            : std::nullopt;
}

} // namespace logapp
