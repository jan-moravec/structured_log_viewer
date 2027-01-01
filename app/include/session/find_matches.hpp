/**
 * @brief What the find bar last searched for in one tab, and what that search found.
 *
 * FindMatches keeps the query of a tab while another one is selected, and the result of the last search, so that
 * stepping through the matches does not search again. A match is a position in the shown rows, so the result is dropped
 * when those change.
 *
 * LogSession owns one. FindController fills it and FindBar keeps the query in it.
 */
#pragma once

#include "models/find_query.hpp"

#include <QObject>

#include <cstdint>
#include <optional>
#include <vector>

namespace logapp
{

class LogFilterModel;

/** @brief The search of one session. */
class FindMatches : public QObject
{
    Q_OBJECT

public:
    /** @brief How many matching rows are kept to tell the position of the current match. */
    static constexpr int MAX_KEPT_ROWS = 10000;

    /** @brief The result of one search. */
    struct Result
    {
        FindQuery query;
        /** @brief Whether sortedRows is incomplete or the search stopped before the last row. */
        bool overflowed = false;
        /** @brief Shown rows that match, in ascending order. */
        std::vector<int> sortedRows;
        /** @brief The number of matches. There may be more if overflowed is set. */
        uint32_t totalMatches = 0;
        /** @brief The number of matches in each bucket of the overview rail. */
        std::vector<uint32_t> bucketCounts;
    };

    /** @brief Keeps the matches of a search in the rows that a proxy shows. */
    FindMatches(const LogFilterModel &shownRows, QObject *parent);

    [[nodiscard]] const FindQuery &LastQuery() const noexcept
    {
        return mQuery;
    }

    void SetLastQuery(FindQuery query) noexcept;

    /** @brief The result of the last search. It is empty once the rows changed. */
    [[nodiscard]] const std::optional<Result> &Kept() const noexcept
    {
        return mResult;
    }

    /** @brief Keeps the result of a search and returns the kept one. */
    const Result &Keep(Result result) noexcept;

    /**
     * @brief Drops the result because the rows changed, and asks for a new search.
     *
     * This happens on its own when the shown rows change. Call it after a change that the proxy does not report, such
     * as hiding a column.
     */
    void Invalidate();

    /** @brief Drops the result without asking for a new search. */
    void Forget() noexcept
    {
        mResult.reset();
    }

signals:
    /** @brief The rows changed, so the last search no longer holds. */
    void outdated();

private:
    FindQuery mQuery;
    std::optional<Result> mResult;
};

} // namespace logapp
