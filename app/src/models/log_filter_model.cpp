#include "models/log_filter_model.hpp"

#include "models/row_order_proxy_model.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/query/row_ordering.hpp>
#include <loglib/table/log_table.hpp>

#include <QAbstractItemModel>
#include <QAbstractProxyModel>
#include <QDebug>
#include <QModelIndex>
#include <QObject>
#include <QVariant>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

namespace logapp
{

LogFilterModel::LogFilterModel(RowOrderProxyModel &rows, QObject *parent)
    : QAbstractProxyModel{parent}, mRowOrder(rows), mLogModel(rows.Log())
{
    QAbstractProxyModel::setSourceModel(&rows);
    ConnectSource();
    RecomputeAcceptedRows();
    RebuildReverseIndex();
}

LogFilterModel::~LogFilterModel() = default;

void LogFilterModel::setSourceModel(QAbstractItemModel * /*sourceModel*/)
{
    Q_ASSERT_X(false, "LogFilterModel::setSourceModel", "the constructor sets the source");
}

void LogFilterModel::ConnectSource()
{
    const QAbstractItemModel *src = sourceModel();
    connect(src, &QAbstractItemModel::rowsInserted, this, &LogFilterModel::OnSourceRowsInserted);
    connect(src, &QAbstractItemModel::rowsAboutToBeRemoved, this, &LogFilterModel::OnSourceRowsAboutToBeRemoved);
    connect(src, &QAbstractItemModel::rowsRemoved, this, &LogFilterModel::OnSourceRowsRemoved);
    connect(src, &QAbstractItemModel::dataChanged, this, &LogFilterModel::OnSourceDataChanged);
    connect(src, &QAbstractItemModel::modelAboutToBeReset, this, &LogFilterModel::OnSourceModelAboutToBeReset);
    connect(src, &QAbstractItemModel::modelReset, this, &LogFilterModel::OnSourceModelReset);
    connect(src, &QAbstractItemModel::layoutAboutToBeChanged, this, &LogFilterModel::OnSourceLayoutAboutToBeChanged);
    connect(src, &QAbstractItemModel::layoutChanged, this, &LogFilterModel::OnSourceLayoutChanged);
    connect(src, &QAbstractItemModel::columnsInserted, this, &LogFilterModel::OnSourceColumnsInserted);
    connect(src, &QAbstractItemModel::columnsRemoved, this, &LogFilterModel::OnSourceColumnsRemoved);
    connect(src, &QAbstractItemModel::columnsAboutToBeMoved, this, &LogFilterModel::OnSourceColumnsAboutToBeMoved);
    connect(src, &QAbstractItemModel::columnsMoved, this, &LogFilterModel::OnSourceColumnsMoved);
    connect(src, &QAbstractItemModel::headerDataChanged, this, &LogFilterModel::OnSourceHeaderDataChanged);
}

void LogFilterModel::SetFilterExpression(loglib::CompiledFilterExpression expression)
{
    const bool wasMatchAll = loglib::AcceptsEverything(mCompiledExpression);
    const bool nowMatchAll = loglib::AcceptsEverything(expression);
    if (wasMatchAll && nowMatchAll)
    {
        // Both trees match every row; skip the rebuild churn.
        mCompiledExpression = std::move(expression);
        return;
    }
    mCompiledExpression = std::move(expression);
    RebuildAcceptedRows();
}

void LogFilterModel::InvalidateOrdering()
{
    mOrdering.reset();
}

void LogFilterModel::ResortIfSortedBy(int column)
{
    if (column >= 0 && mSortColumn == column)
    {
        RebuildAcceptedRows();
    }
}

bool LogFilterModel::FiltersByColumn(int column) const
{
    return std::ranges::any_of(mCompiledExpression.referencedColumns, [column](size_t referenced) {
        return std::cmp_equal(referenced, column);
    });
}

QModelIndex LogFilterModel::index(int row, int column, const QModelIndex &parent) const
{
    if (parent.isValid())
    {
        return {};
    }
    if (row < 0 || column < 0)
    {
        return {};
    }
    if (static_cast<size_t>(row) >= mAcceptedSourceRows.size())
    {
        return {};
    }
    if (column >= sourceModel()->columnCount())
    {
        return {};
    }
    return createIndex(row, column);
}

QModelIndex LogFilterModel::parent(const QModelIndex & /*child*/) const
{
    return {};
}

int LogFilterModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
    {
        return 0;
    }
    return static_cast<int>(mAcceptedSourceRows.size());
}

int LogFilterModel::columnCount(const QModelIndex &parent) const
{
    if (parent.isValid())
    {
        return 0;
    }
    return sourceModel()->columnCount();
}

QModelIndex LogFilterModel::mapToSource(const QModelIndex &proxyIndex) const
{
    if (!proxyIndex.isValid())
    {
        return {};
    }
    const int proxyRow = proxyIndex.row();
    if (proxyRow < 0 || static_cast<size_t>(proxyRow) >= mAcceptedSourceRows.size())
    {
        return {};
    }
    return sourceModel()->index(mAcceptedSourceRows[static_cast<size_t>(proxyRow)], proxyIndex.column());
}

QModelIndex LogFilterModel::mapFromSource(const QModelIndex &sourceIndex) const
{
    if (!sourceIndex.isValid())
    {
        return {};
    }
    const int srcRow = sourceIndex.row();
    if (srcRow < 0 || static_cast<size_t>(srcRow) >= mSourceRowToProxyRow.size())
    {
        return {};
    }
    const int proxyRow = mSourceRowToProxyRow[static_cast<size_t>(srcRow)];
    if (proxyRow == INVISIBLE_SOURCE_ROW)
    {
        return {};
    }
    return createIndex(proxyRow, sourceIndex.column());
}

void LogFilterModel::sort(int column, Qt::SortOrder order)
{
    // Like in QSortFilterProxyModel, -1 means the order of the source.
    if (column < 0)
    {
        if (mSortColumn < 0)
        {
            return;
        }
        emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
        SnapshotPersistentIndices();

        mSortColumn = -1;
        mSortOrder = order;
        std::ranges::sort(mAcceptedSourceRows);
        RebuildReverseIndex();

        RemapPersistentIndicesForRebuild();
        emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
        emit sortChanged();
        return;
    }

    const bool changed = column != mSortColumn || order != mSortOrder;
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    SnapshotPersistentIndices();

    mSortColumn = column;
    mSortOrder = order;
    ApplySortPermutation();
    RebuildReverseIndex();

    RemapPersistentIndicesForRebuild();
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
    if (changed)
    {
        emit sortChanged();
    }
}

void LogFilterModel::ApplySortPermutation()
{
    if (mSortColumn < 0 || mAcceptedSourceRows.size() <= 1)
    {
        return;
    }
    const auto &columns = mLogModel.Layout().Columns();
    if (static_cast<size_t>(mSortColumn) >= columns.size())
    {
        return;
    }

    // Resolve every source row to its log row once, so the sort comparator stays inside loglib and never touches a
    // QModelIndex.
    const std::vector<size_t> logRows = LogRowsInDisplayOrder();

    const loglib::RowOrdering *ordering = CurrentOrdering();
    if (ordering == nullptr)
    {
        return;
    }
    const std::vector<size_t> permutation = ordering->Permute(std::span<const size_t>{logRows});

    std::vector<int> sorted;
    sorted.reserve(mAcceptedSourceRows.size());
    for (const size_t idx : permutation)
    {
        sorted.push_back(mAcceptedSourceRows[idx]);
    }
    mAcceptedSourceRows = std::move(sorted);
}

std::vector<size_t> LogFilterModel::LogRowsInDisplayOrder() const
{
    std::vector<size_t> logRows;
    logRows.reserve(mAcceptedSourceRows.size());
    const DirectRowMapping mapping = RowMapping();
    for (const int sourceRow : mAcceptedSourceRows)
    {
        const int logRow = mapping.Map(sourceRow);
        // Every accepted row was resolved when it was accepted, so a miss means that the proxies changed without a
        // signal. A release build then uses log row 0, which keeps the result as long as the view.
        Q_ASSERT_X(logRow >= 0, "LogFilterModel::LogRowsInDisplayOrder", "source row failed to resolve to a log row");
        logRows.push_back(logRow >= 0 ? static_cast<size_t>(logRow) : size_t{0});
    }
    return logRows;
}

LogFilterModel::DirectRowMapping LogFilterModel::RowMapping() const
{
    return DirectRowMapping{.rowCount = mLogModel.rowCount(), .reversed = mRowOrder.IsReversed()};
}

bool LogFilterModel::LessThanSourceRows(int leftSource, int rightSource) const
{
    const auto &columns = mLogModel.Layout().Columns();
    if (mSortColumn < 0 || static_cast<size_t>(mSortColumn) >= columns.size())
    {
        return leftSource < rightSource;
    }
    const DirectRowMapping mapping = RowMapping();
    const int leftLog = mapping.Map(leftSource);
    const int rightLog = mapping.Map(rightSource);
    if (leftLog < 0 || rightLog < 0)
    {
        return leftSource < rightSource;
    }
    const loglib::RowOrdering *ordering = CurrentOrdering();
    if (ordering == nullptr)
    {
        return leftSource < rightSource;
    }
    return ordering->LessThan(
        static_cast<size_t>(leftLog),
        static_cast<size_t>(rightLog),
        static_cast<size_t>(leftSource),
        static_cast<size_t>(rightSource)
    );
}

bool LogFilterModel::MatchesRulesAtSourceRow(int sourceRow) const
{
    if (loglib::AcceptsEverything(mCompiledExpression))
    {
        return true;
    }
    const int logRow = RowMapping().Map(sourceRow);
    if (logRow < 0)
    {
        return false;
    }
    const auto row = static_cast<size_t>(logRow);
    const loglib::LogTable &table = mLogModel.Table();
    return loglib::EvaluateExpression(mCompiledExpression, table, row);
}

void LogFilterModel::RecomputeAcceptedRows()
{
    mAcceptedSourceRows.clear();

    const int n = sourceModel()->rowCount();
    mAcceptedSourceRows.reserve(static_cast<size_t>(n));
    if (loglib::AcceptsEverything(mCompiledExpression))
    {
        for (int i = 0; i < n; ++i)
        {
            mAcceptedSourceRows.push_back(i);
        }
        return;
    }

    // Loglib filters the table on several threads. It knows table rows only, so convert them to source rows.
    const auto acceptedLogRows = loglib::FilterAcceptedRows(mLogModel.Table(), mCompiledExpression);
    const DirectRowMapping mapping = RowMapping();
    mAcceptedSourceRows.reserve(acceptedLogRows.size());
    for (const size_t logRow : acceptedLogRows)
    {
        const int srcRow = mapping.Map(static_cast<int>(logRow));
        if (srcRow >= 0)
        {
            mAcceptedSourceRows.push_back(srcRow);
        }
    }
    // Loglib returns table rows in ascending order, but the row order can reverse them. The reverse index and later
    // inserts need ascending source rows. If they are in order already, this costs one pass.
    std::ranges::sort(mAcceptedSourceRows);
}

void LogFilterModel::RebuildAcceptedRows()
{
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    SnapshotPersistentIndices();

    RecomputeAcceptedRows();
    if (mSortColumn >= 0)
    {
        ApplySortPermutation();
    }
    RebuildReverseIndex();

    RemapPersistentIndicesForRebuild();
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}

void LogFilterModel::SnapshotPersistentIndices()
{
    const QModelIndexList raw = persistentIndexList();
    mPersistentIndexSnapshot.clear();
    mPersistentIndexSnapshot.reserve(raw.size());
    mPersistentSourceIndexSnapshot.clear();
    mPersistentSourceIndexSnapshot.reserve(raw.size());
    const QAbstractItemModel *src = sourceModel();
    for (const QModelIndex &idx : raw)
    {
        mPersistentIndexSnapshot.append(QPersistentModelIndex{idx});
        if (idx.isValid() && static_cast<size_t>(idx.row()) < mAcceptedSourceRows.size())
        {
            const int srcRow = mAcceptedSourceRows[static_cast<size_t>(idx.row())];
            // Keep a persistent index of the source and not just a row number. If the source changes its order, as
            // RowOrderProxyModel does, the index follows the row.
            mPersistentSourceIndexSnapshot.append(QPersistentModelIndex{src->index(srcRow, idx.column())});
        }
        else
        {
            mPersistentSourceIndexSnapshot.append(QPersistentModelIndex{});
        }
    }
}

void LogFilterModel::RebuildReverseIndex()
{
    const int srcCount = sourceModel()->rowCount();
    mSourceRowToProxyRow.assign(static_cast<size_t>(srcCount), INVISIBLE_SOURCE_ROW);
    for (size_t proxyRow = 0; proxyRow < mAcceptedSourceRows.size(); ++proxyRow)
    {
        const int srcRow = mAcceptedSourceRows[proxyRow];
        if (srcRow >= 0 && static_cast<size_t>(srcRow) < mSourceRowToProxyRow.size())
        {
            mSourceRowToProxyRow[static_cast<size_t>(srcRow)] = static_cast<int>(proxyRow);
        }
    }
}

void LogFilterModel::RemapPersistentIndicesForRebuild()
{
    if (mPersistentIndexSnapshot.isEmpty())
    {
        mPersistentSourceIndexSnapshot.clear();
        return;
    }
    QModelIndexList replacements;
    replacements.reserve(mPersistentIndexSnapshot.size());
    for (qsizetype i = 0; i < mPersistentIndexSnapshot.size(); ++i)
    {
        const QPersistentModelIndex &srcAnchor = mPersistentSourceIndexSnapshot[i];
        if (!srcAnchor.isValid())
        {
            replacements.append(QModelIndex{});
            continue;
        }
        // Read the place of the row now. It is the old one after a sort or a filter, and the new one if the source
        // changed its order.
        const int srcRow = srcAnchor.row();
        const int col = srcAnchor.column();
        if (srcRow < 0 || col < 0 || static_cast<size_t>(srcRow) >= mSourceRowToProxyRow.size())
        {
            replacements.append(QModelIndex{});
            continue;
        }
        const int proxyRow = mSourceRowToProxyRow[static_cast<size_t>(srcRow)];
        if (proxyRow == INVISIBLE_SOURCE_ROW)
        {
            replacements.append(QModelIndex{});
            continue;
        }
        replacements.append(createIndex(proxyRow, col));
    }
    QModelIndexList oldList;
    oldList.reserve(mPersistentIndexSnapshot.size());
    for (const QPersistentModelIndex &p : mPersistentIndexSnapshot)
    {
        oldList.append(QModelIndex{p});
    }
    changePersistentIndexList(oldList, replacements);
    mPersistentIndexSnapshot.clear();
    mPersistentSourceIndexSnapshot.clear();
}

void LogFilterModel::OnSourceRowsInserted(const QModelIndex &parent, int first, int last)
{
    if (parent.isValid())
    {
        return;
    }
    const int insertedCount = last - first + 1;
    if (insertedCount <= 0)
    {
        return;
    }

    // Move the rows behind the insertion back. This keeps the list sorted, because each entry still means the same row.
    for (int &row : mAcceptedSourceRows)
    {
        if (row >= first)
        {
            row += insertedCount;
        }
    }

    // Check the new rows against the filter.
    std::vector<int> newlyAccepted;
    newlyAccepted.reserve(static_cast<size_t>(insertedCount));
    for (int r = first; r <= last; ++r)
    {
        if (MatchesRulesAtSourceRow(r))
        {
            newlyAccepted.push_back(r);
        }
    }

    if (mSortColumn < 0)
    {
        // Without a sort the list is ascending, and moving the later rows has left one gap for all new ones. One pair
        // of signals covers them. A batch can have tens of thousands of rows, so a signal for each would be slow.
        if (!newlyAccepted.empty())
        {
            const auto insertIt = std::ranges::lower_bound(mAcceptedSourceRows, first);
            const int proxyFirst = static_cast<int>(std::distance(mAcceptedSourceRows.begin(), insertIt));
            const int proxyLast = proxyFirst + static_cast<int>(newlyAccepted.size()) - 1;
            beginInsertRows(QModelIndex{}, proxyFirst, proxyLast);
            mAcceptedSourceRows.insert(insertIt, newlyAccepted.begin(), newlyAccepted.end());
            // Update the reverse index before the end of the insertion, so that a listener of rowsInserted can already
            // use it.
            RebuildReverseIndex();
            endInsertRows();
            return;
        }
        // No new row passed, but the reverse index must cover the new source rows.
        RebuildReverseIndex();
        return;
    }

    if (!newlyAccepted.empty())
    {
        // With a sort, find the place of each new row and insert the rows one by one, so that views keep their
        // selection and position. That is slower, but most users sort after the log has loaded.
        for (const int r : newlyAccepted)
        {
            const auto it = std::ranges::lower_bound(mAcceptedSourceRows, r, [this](int lhs, int rhs) {
                return LessThanSourceRows(lhs, rhs);
            });
            const int proxyRow = static_cast<int>(std::distance(mAcceptedSourceRows.begin(), it));
            beginInsertRows(QModelIndex{}, proxyRow, proxyRow);
            mAcceptedSourceRows.insert(it, r);
            endInsertRows();
        }
    }
    // The reverse index is sized off the source row count: refresh
    // whenever the source grew, even if no row passed the filter.
    RebuildReverseIndex();
}

void LogFilterModel::OnSourceRowsAboutToBeRemoved(
    const QModelIndex & /*parent*/, int /*first*/, int /*last*/
)
{
    // Nothing to do yet. OnSourceRowsRemoved does the removal, because it needs a pair of signals for each range of
    // rows.
}

void LogFilterModel::OnSourceRowsRemoved(const QModelIndex &parent, int first, int last)
{
    if (parent.isValid())
    {
        return;
    }
    const int removedCount = last - first + 1;
    if (removedCount <= 0)
    {
        return;
    }

    // First remove the rows that are gone, one range at a time, then move the later ones up.
    std::vector<int> proxyRowsToDrop;
    proxyRowsToDrop.reserve(static_cast<size_t>(removedCount));
    for (size_t i = 0; i < mAcceptedSourceRows.size(); ++i)
    {
        const int sr = mAcceptedSourceRows[i];
        if (sr >= first && sr <= last)
        {
            proxyRowsToDrop.push_back(static_cast<int>(i));
        }
    }

    // Join neighbors into ranges and remove them from the bottom up, so that the numbers of the other ranges stay
    // right.
    auto coalesceRanges = [&proxyRowsToDrop]() {
        std::vector<std::pair<int, int>> ranges;
        if (proxyRowsToDrop.empty())
        {
            return ranges;
        }
        int rangeStart = proxyRowsToDrop.front();
        int rangeEnd = rangeStart;
        for (size_t i = 1; i < proxyRowsToDrop.size(); ++i)
        {
            const int p = proxyRowsToDrop[i];
            if (p == rangeEnd + 1)
            {
                rangeEnd = p;
            }
            else
            {
                ranges.emplace_back(rangeStart, rangeEnd);
                rangeStart = p;
                rangeEnd = p;
            }
        }
        ranges.emplace_back(rangeStart, rangeEnd);
        return ranges;
    };
    std::vector<std::pair<int, int>> ranges = coalesceRanges();

    for (const auto [proxyFirst, proxyLast] : std::views::reverse(ranges))
    {
        beginRemoveRows(QModelIndex{}, proxyFirst, proxyLast);
        mAcceptedSourceRows.erase(
            mAcceptedSourceRows.begin() + proxyFirst, mAcceptedSourceRows.begin() + proxyLast + 1
        );
        endRemoveRows();
    }

    // Move the rows behind the removal up.
    for (int &sr : mAcceptedSourceRows)
    {
        if (sr > last)
        {
            sr -= removedCount;
        }
    }
    RebuildReverseIndex();
}

void LogFilterModel::OnSourceDataChanged(
    const QModelIndex &topLeft, const QModelIndex &bottomRight, const QList<int> &roles
)
{
    if (!topLeft.isValid() || !bottomRight.isValid())
    {
        return;
    }

    // If the filter tests one of the changed columns, other rows may pass now, so apply it again.
    const int srcColFirst = topLeft.column();
    const int srcColLast = bottomRight.column();
    bool filterTargetsChangedColumn = false;
    for (const size_t column : mCompiledExpression.referencedColumns)
    {
        const auto col = static_cast<int>(column);
        if (col >= srcColFirst && col <= srcColLast)
        {
            filterTargetsChangedColumn = true;
            break;
        }
    }
    if (filterTargetsChangedColumn)
    {
        RebuildAcceptedRows();
        return;
    }

    // Announce the change only for the rows that are shown.
    const int srcFirst = topLeft.row();
    const int srcLast = bottomRight.row();
    int proxyFirst = -1;
    int proxyLast = -1;
    for (int sr = srcFirst; sr <= srcLast; ++sr)
    {
        if (sr < 0 || static_cast<size_t>(sr) >= mSourceRowToProxyRow.size())
        {
            continue;
        }
        const int pr = mSourceRowToProxyRow[static_cast<size_t>(sr)];
        if (pr == INVISIBLE_SOURCE_ROW)
        {
            continue;
        }
        proxyFirst = proxyFirst < 0 ? pr : std::min(proxyFirst, pr);
        proxyLast = proxyLast < 0 ? pr : std::max(proxyLast, pr);
    }
    if (proxyFirst >= 0)
    {
        emit dataChanged(index(proxyFirst, srcColFirst), index(proxyLast, srcColLast), roles);
    }
}

void LogFilterModel::OnSourceModelAboutToBeReset()
{
    beginResetModel();
}

void LogFilterModel::OnSourceModelReset()
{
    mAcceptedSourceRows.clear();
    mSourceRowToProxyRow.clear();
    mOrdering.reset();
    // Filter the new rows on several threads. Checking row by row would make a large reload slow.
    RecomputeAcceptedRows();
    if (mSortColumn >= 0)
    {
        ApplySortPermutation();
    }
    RebuildReverseIndex();
    endResetModel();
}

void LogFilterModel::OnSourceLayoutAboutToBeChanged()
{
    // Note where the persistent indexes point, for the end of the layout change. This mostly happens when
    // RowOrderProxyModel reverses the rows.
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    SnapshotPersistentIndices();
}

void LogFilterModel::OnSourceLayoutChanged()
{
    // The source may have changed its order. Its start of the layout change was already passed on, so do not emit that
    // signal again.
    // Filter on several threads. Checking row by row here would make reversing a large log slow.
    RecomputeAcceptedRows();
    if (mSortColumn >= 0)
    {
        ApplySortPermutation();
    }
    RebuildReverseIndex();
    RemapPersistentIndicesForRebuild();
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}

void LogFilterModel::OnSourceColumnsInserted(const QModelIndex &parent, int first, int last)
{
    if (parent.isValid())
    {
        return;
    }
    beginInsertColumns(QModelIndex{}, first, last);
    if (mSortColumn >= first)
    {
        mSortColumn += (last - first + 1);
    }
    endInsertColumns();
}

void LogFilterModel::OnSourceColumnsRemoved(const QModelIndex &parent, int first, int last)
{
    if (parent.isValid())
    {
        return;
    }
    beginRemoveColumns(QModelIndex{}, first, last);
    if (mSortColumn >= first && mSortColumn <= last)
    {
        mSortColumn = -1;
    }
    else if (mSortColumn > last)
    {
        mSortColumn -= (last - first + 1);
    }
    endRemoveColumns();
}

void LogFilterModel::OnSourceColumnsAboutToBeMoved(
    const QModelIndex &parent, int from, int toLast, const QModelIndex &dest, int destColumn
)
{
    // Pass the column move on. Ignore moves below the top level. Qt can also refuse a move, and then neither the end of
    // the move nor the sort column may follow it.
    if (parent.isValid() || dest.isValid())
    {
        mInSourceColumnMove = false;
        return;
    }
    mInSourceColumnMove = beginMoveColumns(QModelIndex{}, from, toLast, QModelIndex{}, destColumn);
}

void LogFilterModel::OnSourceColumnsMoved(
    const QModelIndex & /*parent*/, int from, int toLast, const QModelIndex & /*dest*/, int destColumn
)
{
    // The sort column may have moved. The rows stay as they are. Skip this for a move that was not passed on, because
    // its numbers do not refer to these columns.
    if (mInSourceColumnMove)
    {
        const int span = toLast - from + 1;
        if (mSortColumn >= 0)
        {
            if (mSortColumn >= from && mSortColumn <= toLast)
            {
                mSortColumn = destColumn + (mSortColumn - from);
                if (destColumn > toLast)
                {
                    mSortColumn -= span;
                }
            }
            else if (mSortColumn > toLast && mSortColumn < destColumn)
            {
                mSortColumn -= span;
            }
            else if (mSortColumn >= destColumn && mSortColumn < from)
            {
                mSortColumn += span;
            }
        }
        endMoveColumns();
        mInSourceColumnMove = false;
    }
}

void LogFilterModel::OnSourceHeaderDataChanged(Qt::Orientation orientation, int first, int last)
{
    emit headerDataChanged(orientation, first, last);
}

const loglib::RowOrdering *LogFilterModel::CurrentOrdering() const
{
    if (mSortColumn < 0 || static_cast<size_t>(mSortColumn) >= mLogModel.Layout().Columns().size())
    {
        return nullptr;
    }
    const auto column = static_cast<size_t>(mSortColumn);
    const loglib::SortDirection direction =
        mSortOrder == Qt::AscendingOrder ? loglib::SortDirection::Ascending : loglib::SortDirection::Descending;
    if (!mOrdering.has_value() || mOrdering->Column() != column || mOrdering->Direction() != direction ||
        mOrdering->IsOutdated())
    {
        mOrdering.emplace(mLogModel.Table(), column, direction);
    }
    return &*mOrdering;
}

void LogFilterModel::ForEachMatchingRow(
    const QModelIndex &start, const FindMatcher &matcher, bool forward, int skipFirstN, const MatchRowCallback &onMatch
) const
{
    // Nothing can match, so do not read the cells.
    if (matcher.IsEmpty() || !matcher.IsValid())
    {
        return;
    }
    const int rowCount = this->rowCount(start.parent());
    const int columnCount = this->columnCount(start.parent());

    const int startRow = start.row();
    const int startColumn = start.column();

    // Read the shown text from the table directly, which saves a QVariant for each cell. The table row is the same for
    // all columns, so the caller looks it up once.
    auto probeCell = [&](const QModelIndex &proxyIndex, int logRowCached) -> bool {
        if (logRowCached >= 0)
        {
            const std::string formatted = mLogModel.Table().FormattedValueAt(
                static_cast<size_t>(logRowCached), static_cast<size_t>(proxyIndex.column())
            );
            return matcher.Matches(LogModel::ConvertToSingleLineCompactQString(formatted));
        }
        return matcher.Matches(this->data(proxyIndex, Qt::DisplayRole).toString());
    };

    constexpr int LOG_ROW_UNRESOLVED = -2;

    auto resolveLogRow = [&](const QModelIndex &probeProxyIndex, int &cache) {
        if (cache == LOG_ROW_UNRESOLVED)
        {
            cache = RowMapping().Map(mapToSource(probeProxyIndex).row());
        }
    };

    // Skip hidden columns. The user could not see what matched.
    const auto &columnsForVisibility = mLogModel.Layout().Columns();
    auto isColumnHidden = [&columnsForVisibility](int column) {
        const auto idx = static_cast<size_t>(column);
        return idx < columnsForVisibility.size() && !columnsForVisibility[idx].visible;
    };

    // Returns true if onMatch asked to stop.
    auto scanRow = [&](int actualRow) -> bool {
        int logRowCached = LOG_ROW_UNRESOLVED;
        for (int col = 0; col < columnCount; ++col)
        {
            const int actualColumn = (startColumn + col) % columnCount;
            if (isColumnHidden(actualColumn))
            {
                continue;
            }
            const QModelIndex proxyIndex = this->index(actualRow, actualColumn, start.parent());
            resolveLogRow(proxyIndex, logRowCached);
            if (probeCell(proxyIndex, logRowCached))
            {
                if (!onMatch(proxyIndex))
                {
                    return true;
                }
                break;
            }
        }
        return false;
    };

    for (int step = 0; step < rowCount; ++step)
    {
        // The skipped rows are the last ones on the way around.
        const int distance = (skipFirstN + step) % rowCount;
        int row = forward ? startRow + distance : startRow - distance;
        if (row >= rowCount)
        {
            row -= rowCount;
        }
        else if (row < 0)
        {
            row += rowCount;
        }
        if (scanRow(row))
        {
            return;
        }
    }
}

QList<QModelIndex> LogFilterModel::MatchRow(
    const QModelIndex &start, const FindMatcher &matcher, int hits, bool forward, int skipFirstN
) const
{
    QList<QModelIndex> result;
    // Zero would stop after the first match instead of before it.
    Q_ASSERT(hits == UNLIMITED_HITS || hits >= 1);
    const bool unlimited = (hits == UNLIMITED_HITS);
    if (!unlimited && hits > 0)
    {
        result.reserve(hits);
    }
    ForEachMatchingRow(start, matcher, forward, skipFirstN, [&](const QModelIndex &proxyIndex) -> bool {
        result.append(proxyIndex);
        return unlimited || result.size() < hits;
    });
    return result;
}

namespace
{

/** What FindRowAtOrAfter searches, with the ways to get from a row of the screen to one of the log and back. */
struct TimeSearch
{
    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    const LogFilterModel &proxy;
    const RowOrderProxyModel &rowOrder;
    const LogModel &model;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
    int column;
    std::int64_t time;

    /** The time of a row of the log. Empty if it has none. */
    [[nodiscard]] std::optional<std::int64_t> TimeAt(int sourceRow) const
    {
        return loglib::AsEpochMicroseconds(
            model.Table().ValueAt(static_cast<std::size_t>(sourceRow), static_cast<std::size_t>(column))
        );
    }

    /** Whether a row of the log has a time at or after the searched one. */
    [[nodiscard]] bool IsLate(int sourceRow) const
    {
        const auto at = TimeAt(sourceRow);
        return at.has_value() && *at >= time;
    }

    [[nodiscard]] bool IsVisible(int sourceRow) const
    {
        const QModelIndex midIdx = rowOrder.mapFromSource(model.index(sourceRow, 0));
        return midIdx.isValid() && proxy.mapFromSource(midIdx).isValid();
    }

    /** The row of the log that a row of the screen shows. Gives -1 while the proxies are being rearranged. */
    [[nodiscard]] int SourceRowAt(int proxyRow) const
    {
        const QModelIndex midIdx = proxy.mapToSource(proxy.index(proxyRow, 0));
        if (!midIdx.isValid())
        {
            return -1;
        }
        const QModelIndex sourceIdx = rowOrder.mapToSource(midIdx);
        return sourceIdx.isValid() ? sourceIdx.row() : -1;
    }
};

/**
 * The first row of a log with times in order from which every row with a time is late enough, or the row count.
 *
 * It searches the rows directly, because an index of them would cost about 40 MiB for 10 million rows.
 */
int FirstLateRow(const TimeSearch &search, int rowCount)
{
    // A row without a timestamp says nothing about the order, so each step walks forward to the next row that has one.
    // Before lo, every row is too early or has no timestamp. From hi on, every row is late enough or has none.
    int lo = 0;
    int hi = rowCount;
    while (lo < hi)
    {
        const int mid = lo + ((hi - lo) / 2);
        int probe = mid;
        std::optional<std::int64_t> probeTime;
        for (; probe < hi; ++probe)
        {
            probeTime = search.TimeAt(probe);
            if (probeTime.has_value())
            {
                break;
            }
        }
        if (!probeTime.has_value())
        {
            // No row from mid to hi has a timestamp.
            hi = mid;
        }
        else if (*probeTime < search.time)
        {
            lo = probe + 1;
        }
        else
        {
            hi = probe;
        }
    }
    return lo;
}

/** Of the visible rows that are late enough, the first one of the log from firstRow on. -1 if there is none. */
int FirstVisibleLateRowFrom(const TimeSearch &search, int firstRow)
{
    // Walk the visible rows, because a strict filter leaves only a few of them.
    int best = -1;
    const int proxyRowCount = search.proxy.rowCount();
    for (int proxyRow = 0; proxyRow < proxyRowCount; ++proxyRow)
    {
        const int sourceRow = search.SourceRowAt(proxyRow);
        if (sourceRow < firstRow || !search.IsLate(sourceRow))
        {
            continue;
        }
        if (best < 0 || sourceRow < best)
        {
            best = sourceRow;
        }
    }
    return best;
}

/** Of all visible rows that are late enough, the one with the earliest time. -1 if there is none. */
int EarliestVisibleLateRow(const TimeSearch &search)
{
    int best = -1;
    std::int64_t bestTime = std::numeric_limits<std::int64_t>::max();
    const int proxyRowCount = search.proxy.rowCount();
    for (int proxyRow = 0; proxyRow < proxyRowCount; ++proxyRow)
    {
        const int sourceRow = search.SourceRowAt(proxyRow);
        if (sourceRow < 0)
        {
            continue;
        }
        const auto at = search.TimeAt(sourceRow);
        if (at.has_value() && *at >= search.time && *at < bestTime)
        {
            bestTime = *at;
            best = sourceRow;
        }
    }
    return best;
}

/** Of all visible rows that are late enough, the one that is first on the screen. -1 if there is none. */
int TopmostLateRow(const TimeSearch &search)
{
    const int proxyRowCount = search.proxy.rowCount();
    for (int proxyRow = 0; proxyRow < proxyRowCount; ++proxyRow)
    {
        const int sourceRow = search.SourceRowAt(proxyRow);
        if (sourceRow >= 0 && search.IsLate(sourceRow))
        {
            return sourceRow;
        }
    }
    return -1;
}

} // namespace

int FindRowAtOrAfter(const LogFilterModel &proxy, int column, std::int64_t time)
{
    const RowOrderProxyModel &rowOrder = proxy.RowOrder();
    const LogModel &model = rowOrder.Log();
    const int sourceRowCount = model.rowCount();
    if (column < 0 || sourceRowCount == 0)
    {
        return -1;
    }
    // Rows without a timestamp are skipped. Treating them as very old or very new would break the binary search.
    const TimeSearch search{.proxy = proxy, .rowOrder = rowOrder, .model = model, .column = column, .time = time};

    // With a user sort, the first row on the screen counts, even if it is not the earliest one.
    if (proxy.SortColumn() >= 0)
    {
        return TopmostLateRow(search);
    }
    if (!model.TimestampsAreMonotonic())
    {
        return EarliestVisibleLateRow(search);
    }
    const int first = FirstLateRow(search, sourceRowCount);
    if (first >= sourceRowCount)
    {
        return -1;
    }
    // Without a filter this row is usually visible, so the walk over the screen is not needed.
    if (search.IsLate(first) && search.IsVisible(first))
    {
        return first;
    }
    return FirstVisibleLateRowFrom(search, first);
}

} // namespace logapp
