#include "window/find_controller.hpp"

#include "docks/find_dock.hpp"
#include "models/find_matcher.hpp"
#include "models/log_filter_model.hpp"
#include "models/overview_rail_model.hpp"
#include "session/log_session.hpp"
#include "views/find_record_widget.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <QApplication>
#include <QItemSelectionModel>
#include <QModelIndex>
#include <QModelIndexList>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

FindController::FindController(FindDock *dock, QObject *parent)
    : QObject(parent), mDock(dock)
{
    const FindRecordWidget *const bar = dock->Widget();
    connect(bar, &FindRecordWidget::FindRecords, this, &FindController::SelectMatch);
    connect(bar, &FindRecordWidget::MatchCountRequested, this, &FindController::ShowMatchCount);
    connect(dock, &FindDock::revealed, this, [this] {
        // The matches or the current row may have changed while the bar was hidden.
        mDock->Widget()->BumpMatchCountDebounce();
        MarkMatches();
    });
    // The marks belong to the count in the bar. A bar behind another dock only reports its visibility.
    connect(dock, &FindDock::closed, this, &FindController::ClearMarks);
    connect(dock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (!visible)
        {
            ClearMarks();
        }
    });
}

void FindController::Bind(LogSession *session, LogSessionView *view)
{
    mConnections.Clear();
    if (view != nullptr)
    {
        // The bar can be closed before the last tab is shown again.
        ClearMarks();
    }
    mSession = session;
    mView = view;
    if (session == nullptr || view == nullptr)
    {
        return;
    }
    mConnections += connect(session, &LogSession::findMatchesOutdated, this, [this] {
        ClearMatches();
        if (mDock->isVisible())
        {
            mDock->Widget()->BumpMatchCountDebounce();
        }
    });
    const OverviewRailModel *const rail = view->OverviewRailModelPtr();
    mConnections += connect(rail, &OverviewRailModel::bucketsChanged, this, [this, rail] {
        const auto &matches = mSession->FindMatchCacheState();
        const bool isMarked =
            matches.has_value() && matches->bucketCounts.size() == rail->BucketCount() && rail->HasMatchTicks();
        if (!isMarked)
        {
            MarkMatches();
        }
    });
    MarkMatches();
}

void FindController::Toggle()
{
    if (HoldsFocus())
    {
        mDock->close();
        return;
    }
    mDock->RevealAndFocus();
}

void FindController::Repeat(bool forward)
{
    if (mSession.isNull())
    {
        return;
    }
    const FindQuery query = mDock->Widget()->Query();
    if (query.text.isEmpty())
    {
        mDock->RevealAndFocus();
        return;
    }
    const bool found = SelectMatch(query, forward);
    if (found || mDock->isVisible())
    {
        return;
    }
    // Without the bar, nothing else tells the user why the selection stays where it is.
    const FindMatcher matcher(query);
    mSession->ShowStatus(
        matcher.IsValid() ? tr("No matches for \"%1\".").arg(query.text)
                          : tr("The search pattern is invalid: %1").arg(matcher.ErrorText())
    );
}

bool FindController::HoldsFocus() const
{
    return mDock->isVisible() && mDock->isAncestorOf(QApplication::focusWidget());
}

bool FindController::SelectMatch(const FindQuery &query, bool forward)
{
    if (mSession.isNull() || mView.isNull())
    {
        return false;
    }
    LogTableView *const table = mView->TableView();
    QItemSelectionModel *const selection = table->selectionModel();
    const QModelIndex start = table->currentIndex().isValid() ? table->currentIndex() : table->model()->index(0, 0);
    // The selected row is the match that was found last.
    const int skipped = selection->isRowSelected(start.row()) ? 1 : 0;
    const QModelIndexList matches =
        mSession->FilterProxy()->MatchRow(start, FindMatcher(query), /*hits=*/1, forward, skipped);
    if (!matches.isEmpty())
    {
        const QModelIndex &match = matches.front();
        table->clearSelection();
        table->scrollTo(match);
        selection->select(match, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        selection->setCurrentIndex(match, QItemSelectionModel::NoUpdate);
    }
    ShowMatchCount(query);
    return !matches.isEmpty();
}

void FindController::ShowMatchCount(const FindQuery &query)
{
    // The bar asks a moment after the last key, and it may be closed by then.
    if (mSession.isNull() || mView.isNull() || !mDock->isVisible())
    {
        return;
    }
    FindRecordWidget *const bar = mDock->Widget();
    const FindMatcher matcher(query);
    mView->TableView()->SetFindMatcher(matcher);
    if (matcher.IsEmpty())
    {
        ClearMatches();
        bar->ClearResult();
        return;
    }
    if (!matcher.IsValid())
    {
        ClearMatches();
        bar->ShowInvalidPattern(matcher.ErrorText());
        return;
    }
    if (mSession->FilterProxy()->rowCount() == 0)
    {
        ClearMatches();
        bar->SetMatchInfo(0, 0);
        return;
    }
    const LogSession::FindMatchCache *matches = Matches();
    if (matches == nullptr || matches->query != query)
    {
        matches = &CountMatches(query);
        MarkMatches();
    }
    bar->SetMatchInfo(PositionOfCurrentRow(*matches), static_cast<int>(matches->totalMatches), matches->overflowed);
}

const LogSession::FindMatchCache *FindController::Matches() const
{
    const auto &matches = mSession->FindMatchCacheState();
    return matches.has_value() ? &*matches : nullptr;
}

const LogSession::FindMatchCache &FindController::CountMatches(const FindQuery &query)
{
    const LogFilterModel *const rows = mSession->FilterProxy();
    const auto rowCount = static_cast<std::size_t>(rows->rowCount());
    const std::size_t bucketCount = mView->OverviewRailModelPtr()->BucketCount();
    constexpr std::size_t MAX_ROWS = LogSession::MAX_FIND_MATCH_COUNT;

    LogSession::FindMatchCache matches{.query = query};
    matches.sortedRows.reserve(std::min(rowCount, MAX_ROWS));
    matches.bucketCounts.resize(bucketCount);
    std::size_t markedBuckets = 0;
    rows->ForEachMatchingRow(
        rows->index(0, 0),
        FindMatcher(query),
        /*forward=*/true,
        /*skipFirstN=*/0,
        [&](const QModelIndex &match) {
            ++matches.totalMatches;
            if (bucketCount > 0)
            {
                const std::size_t bucket = static_cast<std::size_t>(match.row()) * bucketCount / rowCount;
                if (matches.bucketCounts[bucket]++ == 0)
                {
                    ++markedBuckets;
                }
            }
            if (matches.sortedRows.size() < MAX_ROWS)
            {
                matches.sortedRows.push_back(match.row());
            }
            // The bar shows more than the maximum as a plus sign, and the rail shows whether a bucket has a match. So
            // nothing that is shown can change any more once both are full.
            matches.overflowed = matches.totalMatches > MAX_ROWS;
            return !matches.overflowed || markedBuckets < bucketCount;
        }
    );
    // PositionOfCurrentRow searches the rows.
    Q_ASSERT(std::ranges::is_sorted(matches.sortedRows));
    return mSession->SetFindMatchCache(std::move(matches));
}

int FindController::PositionOfCurrentRow(const LogSession::FindMatchCache &matches) const
{
    const QModelIndex current = mView->TableView()->currentIndex();
    const std::vector<int> &rows = matches.sortedRows;
    const auto found = std::ranges::lower_bound(rows, current.row());
    const bool isMatch = current.isValid() && found != rows.end() && *found == current.row();
    return isMatch ? static_cast<int>(found - rows.begin()) + 1 : 0;
}

void FindController::MarkMatches()
{
    if (mSession.isNull() || mView.isNull() || !mDock->isVisible())
    {
        return;
    }
    OverviewRailModel *const rail = mView->OverviewRailModelPtr();
    const LogSession::FindMatchCache *matches = Matches();
    if (matches == nullptr)
    {
        return;
    }
    if (rail->BucketCount() > 0 && matches->bucketCounts.size() != rail->BucketCount())
    {
        // The rail has another height now. The kept rows may only be the first ones, so count again.
        const FindQuery query = matches->query;
        matches = &CountMatches(query);
    }
    if (rail->BucketCount() > 0)
    {
        rail->SetMatchBucketCounts(matches->bucketCounts, matches->totalMatches);
    }
    else if (matches->bucketCounts.empty())
    {
        // The rail is hidden. It shows these rows when it appears, until the matches are counted for its height.
        rail->SetMatchProxyRows(matches->sortedRows);
    }
}

void FindController::ClearMatches()
{
    if (!mSession.isNull())
    {
        mSession->ResetFindMatchCache();
    }
    ClearRailMarks();
}

void FindController::ClearRailMarks()
{
    if (!mView.isNull())
    {
        mView->OverviewRailModelPtr()->SetMatchProxyRows({});
    }
}

void FindController::ClearMarks()
{
    ClearRailMarks();
    if (!mView.isNull())
    {
        mView->TableView()->SetFindMatcher({});
    }
}
