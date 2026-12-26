/**
 * @brief The proxy that filters and sorts the rows of a log.
 *
 * It takes the place of QSortFilterProxyModel, which asks the model for every cell through a QVariant. This one lets
 * loglib filter and sort the LogTable directly, on several threads, and keeps only the resulting list of rows.
 */
#pragma once

#include "models/log_model.hpp"

#include <loglib/core/key_index.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/query/row_ordering.hpp>

#include <QAbstractProxyModel>
#include <QList>
#include <QMetaObject>
#include <QPersistentModelIndex>
#include <QString>
#include <QVariant>

#include <cstddef>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

/**
 * @brief Shows the rows that pass the filter, in the order of the sort column.
 *
 * Set the source model first, then SetLogModel, then the filter. Setting a source model clears the filter.
 */
class LogFilterModel : public QAbstractProxyModel
{
    Q_OBJECT

public:
    explicit LogFilterModel(QObject *parent = nullptr);
    ~LogFilterModel() override;

    /**
     * @brief Sets the model whose table the filters read. It must be at the bottom of the source chain.
     *
     * Set it before a filter. Without it a filter lets no row through, and a debug build stops.
     */
    void SetLogModel(LogModel *logModel);

    void setSourceModel(QAbstractItemModel *sourceModel) override;

    /** @brief The number of hits that means all of them. */
    static constexpr int UNLIMITED_HITS = -1;

    /**
     * @brief Turns the options of the find bar into flags for MatchRow.
     *
     * The kinds of match in Qt::MatchFlag are alternatives and not bits. Combining two of them would quietly give
     * another kind, so build the flags only here.
     */
    [[nodiscard]] static Qt::MatchFlags ComposeFindFlags(bool wildcards, bool regularExpressions);

    /**
     * @brief Finds rows with a cell that matches a value.
     *
     * Give the most rows to return in hits, which is at least one or UNLIMITED_HITS.
     */
    QList<QModelIndex> MatchRow(
        const QModelIndex &start,
        int role,
        const QVariant &value,
        int hits = 1,
        Qt::MatchFlags flags = Qt::MatchStartsWith | Qt::MatchWrap,
        bool forward = true,
        int skipFirstN = 0
    ) const;

    /**
     * @brief Receives a matching row and returns whether to go on.
     *
     * The index points at the first matching column of the row.
     */
    using MatchRowCallback = std::function<bool(const QModelIndex &proxyIndex)>;

    /**
     * @brief Calls a function for each matching row.
     *
     * It finds the same rows as MatchRow without building a list, which saves memory when there are very many.
     */
    void ForEachMatchingRow(
        const QModelIndex &start,
        int role,
        const QVariant &value,
        Qt::MatchFlags flags,
        bool forward,
        int skipFirstN,
        const MatchRowCallback &onMatch
    ) const;

    /** @brief Replaces the filter and applies it. An empty one shows every row. */
    void SetFilterExpression(loglib::CompiledFilterExpression expression);

    /** @brief Shows the rows that pass all the rules. For tests. */
    void SetFilterRules(std::vector<loglib::RowPredicate> rules);

    /** @brief The current filter. For tests. */
    [[nodiscard]] const loglib::CompiledFilterExpression &FilterExpressionForTest() const noexcept
    {
        return mCompiledExpression;
    }

    /** @brief Drops the prepared sort order. Call it when a column lost its dictionary. */
    void InvalidateOrdering();

    /**
     * @brief Sorts again if the rows are sorted by this column.
     *
     * Call it when the type of the column changed. Levels sort by severity and enumerations by text, so the order can
     * differ.
     */
    void ResortIfSortedBy(int column);

    /** @brief Whether the current filter tests this column. */
    [[nodiscard]] bool FiltersByColumn(int column) const;

    /** @brief The column the rows are sorted by, or -1 for the order of the source. */
    [[nodiscard]] int SortColumn() const noexcept
    {
        return mSortColumn;
    }
    [[nodiscard]] Qt::SortOrder SortOrder() const noexcept
    {
        return mSortOrder;
    }

    /**
     * @brief The LogTable row behind each proxy row, from top to bottom.
     *
     * It lets a scan over the whole view, such as a sort or the overview rail, read the table without creating a
     * QModelIndex per row. Empty when no LogModel is bound.
     */
    [[nodiscard]] std::vector<size_t> LogRowsInDisplayOrder() const;

#ifdef LOGAPP_BUILD_TESTING
    /** @brief Whether a sort order is prepared. For tests. */
    [[nodiscard]] bool HasOrderingForTest() const
    {
        return mOrdering.has_value();
    }
#endif

    // QAbstractProxyModel / QAbstractItemModel overrides.
    [[nodiscard]] QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    [[nodiscard]] QModelIndex parent(const QModelIndex &child) const override;
    [[nodiscard]] int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    [[nodiscard]] int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    [[nodiscard]] QModelIndex mapToSource(const QModelIndex &proxyIndex) const override;
    [[nodiscard]] QModelIndex mapFromSource(const QModelIndex &sourceIndex) const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

private:
    /**
     * @brief Converts between source rows and LogTable rows by arithmetic.
     *
     * The source shows either every log row in order or every log row in reverse, so the same formula works in both
     * directions.
     */
    struct DirectRowMapping
    {
        int rowCount = 0;
        bool reversed = false;

        /** @brief The matching row on the other side, or -1 if the row does not exist. */
        [[nodiscard]] int Map(int row) const noexcept
        {
            if (row < 0 || row >= rowCount)
            {
                return -1;
            }
            return reversed ? rowCount - 1 - row : row;
        }
    };

    /**
     * @brief The mapping between the source and the bound LogModel, or nullopt if a proxy other than
     * RowOrderProxyModel sits between them. Then only the walk through the proxies is right.
     */
    [[nodiscard]] std::optional<DirectRowMapping> FindDirectRowMapping() const;

    /**
     * @brief The table row behind an index of the source model, or -1 if the source chain does not end at the LogModel.
     */
    [[nodiscard]] int SourceIndexToLogRow(QModelIndex sourceIdx) const;

    /** @brief The table row behind a source row, or -1. */
    [[nodiscard]] int SourceRowToLogRow(int sourceRow) const;

    /** @brief The source row that shows a table row, or -1 if a proxy in between hides it. */
    [[nodiscard]] int LogRowToSourceRow(int logRow) const;

    /** @brief Whether a source row passes the filter. */
    [[nodiscard]] bool MatchesRulesAtSourceRow(int sourceRow) const;

    /** @brief Whether one source row sorts before another. Equal rows keep the order of the source. */
    [[nodiscard]] bool LessThanSourceRows(int leftSource, int rightSource) const;

    /** @brief Applies the filter and the sort again, and keeps the selection on its rows. */
    void RebuildAcceptedRows();

    /**
     * @brief Applies the filter without any signal and without sorting. All full passes go through it, so they all run
     * on several threads.
     */
    void RecomputeAcceptedRows();

    /** @brief Sorts the accepted rows without any signal. */
    void ApplySortPermutation();

    /** @brief Updates mSourceRowToProxyRow after mAcceptedSourceRows changed. */
    void RebuildReverseIndex();

    /** @brief Follows the current source instead of the previous one. */
    void RewireSourceConnections();

    /** @brief Updates mProxyChainAbove after the source changed. */
    void RebuildProxyChainCache();

    /** @brief Notes which source row each persistent index points at. Emit layoutAboutToBeChanged first. */
    void SnapshotPersistentIndices();

    /** @brief Points the persistent indexes at the new places of their rows. */
    void RemapPersistentIndicesForRebuild();

    /**
     * @brief The sort order for the current column, or null if the rows are not sorted.
     *
     * It is built when it is missing or no longer fits the column, the direction or the dictionary.
     */
    [[nodiscard]] const loglib::RowOrdering *CurrentOrdering() const;

    LogModel *mLogModel = nullptr;
    loglib::CompiledFilterExpression mCompiledExpression;

    /** @brief The source rows that are shown, from top to bottom. */
    std::vector<int> mAcceptedSourceRows;

    /** @brief Marks a source row that is not shown in mSourceRowToProxyRow. */
    static constexpr int INVISIBLE_SOURCE_ROW = -1;
    std::vector<int> mSourceRowToProxyRow;

    /** @brief The sort column in the source model, or -1 for the order of the source. */
    int mSortColumn = -1;
    Qt::SortOrder mSortOrder = Qt::AscendingOrder;

    /** @brief Set while this proxy passes on a column move that it could begin, so that only such a move is ended. */
    bool mInSourceColumnMove = false;

    /**
     * @brief The persistent indexes during a layout change, and the source cell of each.
     *
     * The source cell is kept as a persistent index too. It then follows its row if the source changes its own order.
     */
    QList<QPersistentModelIndex> mPersistentIndexSnapshot;
    QList<QPersistentModelIndex> mPersistentSourceIndexSnapshot;

    /** @brief The prepared sort order. CurrentOrdering fills it. */
    mutable std::optional<loglib::RowOrdering> mOrdering;

    /** @brief The connections to the current source. */
    std::vector<QMetaObject::Connection> mSourceConnections;

    /**
     * @brief The proxies between the LogModel and the source model, starting at the LogModel. Empty if the source is
     * the LogModel itself.
     */
    std::vector<QAbstractProxyModel *> mProxyChainAbove;

    // Source-signal handlers.
    void OnSourceRowsInserted(const QModelIndex &parent, int first, int last);
    void OnSourceRowsAboutToBeRemoved(const QModelIndex &parent, int first, int last);
    void OnSourceRowsRemoved(const QModelIndex &parent, int first, int last);
    void OnSourceDataChanged(const QModelIndex &topLeft, const QModelIndex &bottomRight, const QList<int> &roles);
    void OnSourceModelAboutToBeReset();
    void OnSourceModelReset();
    void OnSourceLayoutAboutToBeChanged();
    void OnSourceLayoutChanged();
    void OnSourceColumnsInserted(const QModelIndex &parent, int first, int last);
    void OnSourceColumnsRemoved(const QModelIndex &parent, int first, int last);
    void OnSourceColumnsAboutToBeMoved(
        const QModelIndex &parent, int from, int toLast, const QModelIndex &dest, int destColumn
    );
    void OnSourceColumnsMoved(const QModelIndex &parent, int from, int toLast, const QModelIndex &dest, int destColumn);
    void OnSourceHeaderDataChanged(Qt::Orientation orientation, int first, int last);

    static bool Matches(const QVariant &data, const QVariant &value, Qt::MatchFlags flags);
    static bool Matches(const QString &text, const QString &needle, Qt::MatchFlags flags);
};
