/**
 * @brief The proxy that shows the newest row first.
 *
 * It sits between LogModel and LogFilterModel, so sorting and filtering work on rows that are already in display order.
 */
#pragma once

#include <QAbstractProxyModel>
#include <QList>
#include <QMetaObject>

/**
 * @brief Passes the rows on in their order, or in reverse.
 *
 * It calculates the position of a row instead of sorting. A QSortFilterProxyModel would sort all rows again for every
 * batch, and loading a large file would take far too long. Changes of the source are passed on with converted
 * positions, so they stay cheap too.
 */
class RowOrderProxyModel : public QAbstractProxyModel
{
    Q_OBJECT

public:
    explicit RowOrderProxyModel(QObject *parent = nullptr);

    void setSourceModel(QAbstractItemModel *sourceModel) override;

    [[nodiscard]] QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    [[nodiscard]] QModelIndex parent(const QModelIndex &child) const override;
    [[nodiscard]] int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    [[nodiscard]] int columnCount(const QModelIndex &parent = QModelIndex()) const override;

    [[nodiscard]] QModelIndex mapFromSource(const QModelIndex &sourceIndex) const override;
    [[nodiscard]] QModelIndex mapToSource(const QModelIndex &proxyIndex) const override;

    /**
     * @brief Turns the reversed order on or off.
     *
     * The selection stays on the same rows, and the time does not depend on the number of rows. The window calls it
     * from ApplyDisplayOrder, together with the changes that the view needs.
     */
    void SetReversed(bool reversed);

    /** @brief Whether the newest row comes first. */
    [[nodiscard]] bool IsReversed() const noexcept;

private:
    /** @brief Passes changed cells on. In reversed order the first and the last row trade places. */
    void HandleSourceDataChanged(const QModelIndex &topLeft, const QModelIndex &bottomRight, const QList<int> &roles);

    /** @brief Ends the connections to the source that this class made. The base class has its own. */
    void DisconnectSourceConnections();

    bool mReversed = false;

    /** @brief Set while this proxy passes on a column move that it could begin, so that only such a move is ended. */
    bool mInSourceColumnMove = false;

    /** @brief The connections to the source that this class made. */
    QMetaObject::Connection mRowsAboutToBeInsertedConn;
    QMetaObject::Connection mRowsInsertedConn;
    QMetaObject::Connection mRowsAboutToBeRemovedConn;
    QMetaObject::Connection mRowsRemovedConn;
    QMetaObject::Connection mColumnsAboutToBeInsertedConn;
    QMetaObject::Connection mColumnsInsertedConn;
    QMetaObject::Connection mColumnsAboutToBeRemovedConn;
    QMetaObject::Connection mColumnsRemovedConn;
    QMetaObject::Connection mColumnsAboutToBeMovedConn;
    QMetaObject::Connection mColumnsMovedConn;
    QMetaObject::Connection mDataChangedConn;
    QMetaObject::Connection mHeaderDataChangedConn;
    QMetaObject::Connection mModelAboutToBeResetConn;
    QMetaObject::Connection mModelResetConn;
    QMetaObject::Connection mLayoutAboutToBeChangedConn;
    QMetaObject::Connection mLayoutChangedConn;
};
