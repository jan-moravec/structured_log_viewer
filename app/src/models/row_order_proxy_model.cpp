#include "models/row_order_proxy_model.hpp"

#include "models/log_model.hpp"

#include <QList>

namespace logapp
{

RowOrderProxyModel::RowOrderProxyModel(LogModel &log, QObject *parent)
    : QAbstractProxyModel{parent}, mLog(log)
{
    QAbstractProxyModel::setSourceModel(&mLog);
    ConnectRows();
    ConnectColumns();

    // In reversed order the rows of a change are mirrored. The columns are the same in both orders.
    connect(&mLog, &QAbstractItemModel::dataChanged, this, &RowOrderProxyModel::HandleSourceDataChanged);
    connect(
        &mLog, &QAbstractItemModel::headerDataChanged, this, [this](Qt::Orientation orientation, int first, int last) {
            emit headerDataChanged(orientation, first, last);
        }
    );

    // LogModel does not change its layout while rows arrive, so pass the signals on as they are.
    connect(&mLog, &QAbstractItemModel::modelAboutToBeReset, this, [this]() { beginResetModel(); });
    connect(&mLog, &QAbstractItemModel::modelReset, this, [this]() { endResetModel(); });

    connect(
        &mLog,
        &QAbstractItemModel::layoutAboutToBeChanged,
        this,
        [this](const QList<QPersistentModelIndex> &parents, QAbstractItemModel::LayoutChangeHint hint) {
            emit layoutAboutToBeChanged(parents, hint);
        }
    );
    connect(
        &mLog,
        &QAbstractItemModel::layoutChanged,
        this,
        [this](const QList<QPersistentModelIndex> &parents, QAbstractItemModel::LayoutChangeHint hint) {
            emit layoutChanged(parents, hint);
        }
    );
}

void RowOrderProxyModel::setSourceModel(QAbstractItemModel * /*sourceModel*/)
{
    Q_ASSERT_X(false, "RowOrderProxyModel::setSourceModel", "the constructor sets the source");
}

void RowOrderProxyModel::ConnectRows()
{
    connect(
        &mLog,
        &QAbstractItemModel::rowsAboutToBeInserted,
        this,
        [this](const QModelIndex &parent, int first, int last) {
            if (parent.isValid())
            {
                return;
            }
            if (mReversed)
            {
                // In reversed order, rows appended at the end appear at the top, and the others move down. Qt moves
                // the persistent indexes.
                beginInsertRows(QModelIndex(), 0, last - first);
            }
            else
            {
                beginInsertRows(QModelIndex(), first, last);
            }
        }
    );

    connect(&mLog, &QAbstractItemModel::rowsInserted, this, [this](const QModelIndex &parent, int, int) {
        if (parent.isValid())
        {
            return;
        }
        endInsertRows();
    });

    connect(
        &mLog, &QAbstractItemModel::rowsAboutToBeRemoved, this, [this](const QModelIndex &parent, int first, int last) {
            if (parent.isValid())
            {
                return;
            }
            if (mReversed)
            {
                // The rows are still in the source here. They will be gone when rowsRemoved arrives, so work out
                // their mirrored places now.
                const int preRemovalSourceRows = mLog.rowCount();
                beginRemoveRows(QModelIndex(), preRemovalSourceRows - 1 - last, preRemovalSourceRows - 1 - first);
            }
            else
            {
                beginRemoveRows(QModelIndex(), first, last);
            }
        }
    );

    connect(&mLog, &QAbstractItemModel::rowsRemoved, this, [this](const QModelIndex &parent, int, int) {
        if (parent.isValid())
        {
            return;
        }
        endRemoveRows();
    });
}

void RowOrderProxyModel::ConnectColumns()
{
    connect(
        &mLog,
        &QAbstractItemModel::columnsAboutToBeInserted,
        this,
        [this](const QModelIndex &parent, int first, int last) {
            if (parent.isValid())
            {
                return;
            }
            beginInsertColumns(QModelIndex(), first, last);
        }
    );
    connect(&mLog, &QAbstractItemModel::columnsInserted, this, [this](const QModelIndex &parent, int, int) {
        if (parent.isValid())
        {
            return;
        }
        endInsertColumns();
    });

    connect(
        &mLog,
        &QAbstractItemModel::columnsAboutToBeRemoved,
        this,
        [this](const QModelIndex &parent, int first, int last) {
            if (parent.isValid())
            {
                return;
            }
            beginRemoveColumns(QModelIndex(), first, last);
        }
    );
    connect(&mLog, &QAbstractItemModel::columnsRemoved, this, [this](const QModelIndex &parent, int, int) {
        if (parent.isValid())
        {
            return;
        }
        endRemoveColumns();
    });

    connect(
        &mLog,
        &QAbstractItemModel::columnsAboutToBeMoved,
        this,
        [this](
            const QModelIndex &sourceParent,
            int sourceStart,
            int sourceEnd,
            const QModelIndex &destinationParent,
            int destinationColumn
        ) {
            // Ignore moves below the top level, because this model has none. Qt can refuse a move, and then the end
            // must not be called either.
            if (sourceParent.isValid() || destinationParent.isValid())
            {
                mInSourceColumnMove = false;
                return;
            }
            mInSourceColumnMove =
                beginMoveColumns(QModelIndex(), sourceStart, sourceEnd, QModelIndex(), destinationColumn);
        }
    );
    connect(
        &mLog,
        &QAbstractItemModel::columnsMoved,
        this,
        [this](const QModelIndex &, int, int, const QModelIndex &, int) {
            if (mInSourceColumnMove)
            {
                endMoveColumns();
                mInSourceColumnMove = false;
            }
        }
    );
}

QModelIndex RowOrderProxyModel::index(int row, int column, const QModelIndex &parent) const
{
    if (parent.isValid())
    {
        return {};
    }
    return createIndex(row, column);
}

QModelIndex RowOrderProxyModel::parent(const QModelIndex & /*child*/) const
{
    return {};
}

int RowOrderProxyModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : mLog.rowCount();
}

int RowOrderProxyModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : mLog.columnCount();
}

QModelIndex RowOrderProxyModel::mapFromSource(const QModelIndex &sourceIndex) const
{
    if (!sourceIndex.isValid())
    {
        return {};
    }
    if (sourceIndex.parent().isValid())
    {
        return {};
    }
    if (!mReversed)
    {
        return createIndex(sourceIndex.row(), sourceIndex.column());
    }
    const int rows = mLog.rowCount();
    if (rows == 0)
    {
        return {};
    }
    return createIndex(rows - 1 - sourceIndex.row(), sourceIndex.column());
}

QModelIndex RowOrderProxyModel::mapToSource(const QModelIndex &proxyIndex) const
{
    if (!proxyIndex.isValid())
    {
        return {};
    }
    if (!mReversed)
    {
        return mLog.index(proxyIndex.row(), proxyIndex.column(), QModelIndex());
    }
    const int rows = mLog.rowCount();
    if (rows == 0)
    {
        return {};
    }
    return mLog.index(rows - 1 - proxyIndex.row(), proxyIndex.column(), QModelIndex());
}

void RowOrderProxyModel::HandleSourceDataChanged(
    const QModelIndex &topLeft, const QModelIndex &bottomRight, const QList<int> &roles
)
{
    if (!topLeft.isValid() || !bottomRight.isValid())
    {
        return;
    }
    if (!mReversed)
    {
        emit dataChanged(mapFromSource(topLeft), mapFromSource(bottomRight), roles);
        return;
    }
    // Reversed mode: source rect [tlRow..brRow] x [tlCol..brCol]
    // maps to proxy rect [rows-1-brRow..rows-1-tlRow] x [tlCol..brCol].
    // Build the proxy corners manually so the row range stays
    // anchored on the smaller-index corner.
    const int rows = mLog.rowCount();
    if (rows == 0)
    {
        return;
    }
    const QModelIndex proxyTopLeft = createIndex(rows - 1 - bottomRight.row(), topLeft.column());
    const QModelIndex proxyBottomRight = createIndex(rows - 1 - topLeft.row(), bottomRight.column());
    emit dataChanged(proxyTopLeft, proxyBottomRight, roles);
}

void RowOrderProxyModel::SetReversed(bool reversed)
{
    if (mReversed == reversed)
    {
        return;
    }

    // O(persistent-indices) toggle: mirror each stored persistent
    // index around the row-count midpoint in lockstep with the
    // mapping flip. Even the empty-source case emits the layout pair
    // so observers re-bind; with no rows the remap is a no-op.
    emit layoutAboutToBeChanged();

    const QModelIndexList persistents = persistentIndexList();
    QModelIndexList remapped;
    remapped.reserve(persistents.size());
    const int rows = rowCount();
    for (const QModelIndex &idx : persistents)
    {
        if (!idx.isValid() || rows == 0)
        {
            remapped.append(idx);
            continue;
        }
        remapped.append(createIndex(rows - 1 - idx.row(), idx.column()));
    }

    mReversed = reversed;
    if (!persistents.isEmpty())
    {
        changePersistentIndexList(persistents, remapped);
    }

    emit layoutChanged();
}

bool RowOrderProxyModel::IsReversed() const noexcept
{
    return mReversed;
}

} // namespace logapp
