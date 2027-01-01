#include "support/similar_name.hpp"

#include <QList>

#include <algorithm>
#include <numeric>
#include <utility>

namespace logapp
{

namespace
{

/** Counts the letters to add, remove or replace to turn one text into the other (the Levenshtein distance). */
qsizetype CountChanges(const QString &from, const QString &to)
{
    // The number of changes from the letters of the first text so far to each beginning of the second one.
    QList<qsizetype> changes(to.size() + 1);
    std::iota(changes.begin(), changes.end(), 0);
    for (const QChar letter : from)
    {
        qsizetype diagonal = changes.first();
        ++changes.first();
        for (qsizetype index = 1; index < changes.size(); ++index)
        {
            const qsizetype replaced = diagonal + (letter == to.at(index - 1) ? 0 : 1);
            diagonal = changes.at(index);
            changes[index] = std::min({replaced, changes.at(index) + 1, changes.at(index - 1) + 1});
        }
    }
    return changes.last();
}

} // namespace

QString FindSimilarName(const QString &name, const QStringList &names)
{
    constexpr qsizetype MAX_CHANGES = 2;
    const QString wanted = name.toCaseFolded();
    qsizetype best = std::min(MAX_CHANGES + 1, wanted.size());
    QString found;
    for (const QString &candidate : names)
    {
        const qsizetype changes = CountChanges(wanted, candidate.toCaseFolded());
        if (changes < best)
        {
            best = changes;
            found = candidate;
        }
    }
    return found;
}

} // namespace logapp
