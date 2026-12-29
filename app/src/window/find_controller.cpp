#include "window/find_controller.hpp"

#include "models/find_matcher.hpp"
#include "models/log_filter_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "views/find_bar.hpp"
#include "views/find_record_widget.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <QAction>
#include <QApplication>
#include <QItemSelectionModel>
#include <QModelIndex>
#include <QModelIndexList>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QWidget>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

FindController::FindController(FindBar *bar, QWidget *window)
    : QObject(window), mBar(bar), mToggleAction(new QAction(tr("&Find Bar"), window))
{
    mToggleAction->setObjectName(QStringLiteral("actionToggleFind"));
    mToggleAction->setCheckable(true);
    mToggleAction->setToolTip(tr("Show or hide the find bar. Ctrl+F focuses it; Ctrl+F again or Esc closes it."));
    window->addAction(mToggleAction);
    connect(mToggleAction, &QAction::toggled, this, [this](bool on) {
        if (on)
        {
            mBar->RevealAndFocus();
        }
        else
        {
            Close();
        }
    });

    connect(bar->Widget(), &FindRecordWidget::FindRecords, this, &FindController::SelectMatch);
    connect(bar->Widget(), &FindRecordWidget::MatchCountRequested, this, [this](const FindQuery &query) {
        ShowMatchCount(query);
        if (mBar->Widget()->TakeEdit())
        {
            JumpWhileTyping(query);
        }
    });
    connect(bar, &FindBar::closeRequested, this, &FindController::Close);
    connect(bar, &FindBar::revealed, this, [this] {
        const QSignalBlocker blocker(mToggleAction);
        mToggleAction->setChecked(true);
        if (!mView.isNull())
        {
            StartSearchAt(ChosenRow());
        }
        // The matches or the current row may have changed while the bar was hidden.
        mBar->Widget()->BumpMatchCountDebounce();
        MarkMatches();
    });
    connect(bar, &FindBar::closed, this, [this] {
        const QSignalBlocker blocker(mToggleAction);
        mToggleAction->setChecked(false);
        // A change that was not searched yet must not move the selection when the bar opens again.
        (void)mBar->Widget()->TakeEdit();
        // The marks belong to the count in the bar.
        ClearMarks();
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
    // The bar reports the change of its text, which must not reach the matches of either session.
    mSession = nullptr;
    mView = nullptr;
    mBar->Bind(session);
    mSession = session;
    mView = view;
    mSearchStart = QPersistentModelIndex();
    if (session == nullptr || view == nullptr)
    {
        return;
    }
    const LogTableView *const table = view->TableView();
    StartSearchAt(ChosenRow());
    // Every row that the user selects starts the next search, also one that is current already.
    mConnections += connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged, this, [this] {
        if (!mSelectingWhileTyping)
        {
            StartSearchAt(ChosenRow());
        }
    });
    mConnections += connect(table, &QAbstractItemView::pressed, this, &FindController::StartSearchAt);
    mConnections += connect(session, &LogSession::findMatchesOutdated, this, [this] {
        ClearMatches();
        if (mBar->isVisible())
        {
            mBar->Widget()->BumpMatchCountDebounce();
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
        Close();
        return;
    }
    mBar->RevealAndFocus();
}

void FindController::Close()
{
    // Hiding the bar moves the focus to some other widget.
    const bool hadFocus = HoldsFocus();
    mBar->hide();
    if (hadFocus && !mView.isNull())
    {
        mView->TableView()->setFocus(Qt::OtherFocusReason);
    }
}

void FindController::Repeat(bool forward)
{
    if (mSession.isNull())
    {
        return;
    }
    const FindQuery query = mBar->Widget()->Query();
    if (query.text.isEmpty())
    {
        mBar->RevealAndFocus();
        return;
    }
    const bool found = SelectMatch(query, forward);
    if (found || mBar->isVisible())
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
    return mBar->isVisible() && mBar->isAncestorOf(QApplication::focusWidget());
}

bool FindController::SelectMatch(const FindQuery &query, bool forward)
{
    if (mSession.isNull() || mView.isNull())
    {
        return false;
    }
    // Pressing Enter or an arrow searches, so a waiting edit must not move the selection again.
    (void)mBar->Widget()->TakeEdit();
    const QModelIndex chosen = ChosenRow();
    const QModelIndex start = chosen.isValid() ? chosen : FirstRowInView();
    // The selected row is the match that was found last.
    const int skipped = chosen.isValid() ? 1 : 0;
    const FindMatcher matcher(query);
    const QModelIndexList matches = mSession->FilterProxy()->MatchRow(start, matcher, /*hits=*/1, forward, skipped);
    if (!matches.isEmpty())
    {
        // The user wants to read the match, so new rows must not scroll it away.
        emit mView->followTailDisengageRequested();
        SelectCell(matches.front(), matcher);
        StartSearchAt(matches.front());
    }
    ShowMatchCount(query);
    return !matches.isEmpty();
}

void FindController::JumpWhileTyping(const FindQuery &query)
{
    if (mSession.isNull() || mView.isNull() || !mBar->isVisible())
    {
        return;
    }
    // The next rows would scroll back to the newest one at once.
    if (mSession->IsLiveTailSession() && mSession->FollowsNewest())
    {
        return;
    }
    const FindMatcher matcher(query);
    if (!matcher.IsValid() || mSession->FilterProxy()->rowCount() == 0)
    {
        return;
    }
    const QScopedValueRollback selecting(mSelectingWhileTyping, true);
    if (matcher.IsEmpty())
    {
        // An option can also change without a text. Then nothing has moved, and the user may have selected many rows.
        const QModelIndex start = SearchStart();
        const QModelIndex current = mView->TableView()->currentIndex();
        if (start.isValid() && current.isValid() && current.row() != start.row())
        {
            SelectCell(mView->TableView()->FirstShownCell(start.row()), matcher);
        }
        return;
    }
    // The matches are counted already, so a search that finds nothing does not read all rows again.
    if (const LogSession::FindMatchCache *const counted = Matches(); counted == nullptr || counted->totalMatches == 0)
    {
        return;
    }
    if (!SearchStart().isValid())
    {
        // Remember it, so that deleting the text finds the way back.
        StartSearchAt(FirstRowInView());
    }
    const QModelIndexList matches = mSession->FilterProxy()->MatchRow(SearchStart(), matcher);
    if (!matches.isEmpty())
    {
        SelectCell(matches.front(), matcher);
        // The bar also shows the position of the selected match.
        ShowMatchCount(query);
    }
}

void FindController::SelectCell(const QModelIndex &cell, const FindMatcher &matcher)
{
    LogTableView *const table = mView->TableView();
    QItemSelectionModel *const selection = table->selectionModel();
    // The table would scroll to the current cell by itself, also sideways.
    const bool scrollsItself = table->hasAutoScroll();
    table->setAutoScroll(false);
    table->clearSelection();
    selection->select(cell, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    selection->setCurrentIndex(cell, QItemSelectionModel::NoUpdate);
    table->setAutoScroll(scrollsItself);
    table->ShowMatch(cell, matcher);
}

void FindController::StartSearchAt(const QModelIndex &row)
{
    if (mSession.isNull() || mView.isNull())
    {
        return;
    }
    // Without a row, the start stays where it was.
    if (const int sourceRow = mView->SourceRowOf(row); sourceRow >= 0)
    {
        mSearchStart = mSession->Model()->index(sourceRow, 0);
    }
}

QModelIndex FindController::SearchStart() const
{
    if (!mSearchStart.isValid())
    {
        return {};
    }
    const QModelIndex ordered = mSession->RowOrderProxy()->mapFromSource(mSearchStart);
    return mSession->FilterProxy()->mapFromSource(ordered);
}

QModelIndex FindController::ChosenRow() const
{
    const LogTableView *const table = mView->TableView();
    const QModelIndex current = table->currentIndex();
    return current.isValid() && table->selectionModel()->isRowSelected(current.row()) ? current : QModelIndex();
}

QModelIndex FindController::FirstRowInView() const
{
    const LogTableView *const table = mView->TableView();
    return table->model()->index(std::max(0, table->rowAt(0)), 0);
}

void FindController::ShowMatchCount(const FindQuery &query)
{
    // The bar asks a moment after the last key, and it may be closed by then.
    if (mSession.isNull() || mView.isNull() || !mBar->isVisible())
    {
        return;
    }
    FindRecordWidget *const bar = mBar->Widget();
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
    if (mSession.isNull() || mView.isNull() || !mBar->isVisible())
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
