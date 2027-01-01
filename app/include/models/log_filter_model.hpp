/**
 * @brief The proxy that filters and sorts the rows of a log.
 *
 * It takes the place of QSortFilterProxyModel, which asks the model for every cell through a QVariant. This one lets
 * loglib filter and sort the LogTable directly, on several threads, and keeps only the resulting list of rows.
 */
#pragma once

#include "models/find_matcher.hpp"
#include "models/log_model.hpp"

#include <loglib/core/key_index.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/query/row_ordering.hpp>

#include <QAbstractProxyModel>
#include <QList>
#include <QPersistentModelIndex>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

namespace logapp
{

class RowOrderProxyModel;

/** @brief Shows the rows that pass the filter, in the order of the sort column. */
class LogFilterModel : public QAbstractProxyModel
{
    Q_OBJECT

public:
    /** @brief Shows every row of the source at first. The source and its log must outlive this proxy. */
    explicit LogFilterModel(RowOrderProxyModel &rows, QObject *parent = nullptr);
    ~LogFilterModel() override;

    /** @brief The proxy below this one. It is the source model. */
    [[nodiscard]] const RowOrderProxyModel &RowOrder() const noexcept
    {
        return mRowOrder;
    }

    /** @brief The number of hits that means all of them. */
    static constexpr int UNLIMITED_HITS = -1;

    /**
     * @brief Finds rows with a visible cell that matches a search.
     *
     * It starts at a row and goes on at the other end when it reaches the last or the first one. Give the most rows to
     * return in hits, which is at least one or UNLIMITED_HITS. The rows to skip come last instead of first, so the row
     * where the search starts is found again if it is the only match.
     */
    QList<QModelIndex> MatchRow(
        const QModelIndex &start, const FindMatcher &matcher, int hits = 1, bool forward = true, int skipFirstN = 0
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
        const FindMatcher &matcher,
        bool forward,
        int skipFirstN,
        const MatchRowCallback &onMatch
    ) const;

    /** @brief Replaces the filter and applies it. An empty one shows every row. */
    void SetFilterExpression(loglib::CompiledFilterExpression expression);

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
     * QModelIndex per row.
     */
    [[nodiscard]] std::vector<size_t> LogRowsInDisplayOrder() const;

    // QAbstractProxyModel / QAbstractItemModel overrides.
    [[nodiscard]] QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    [[nodiscard]] QModelIndex parent(const QModelIndex &child) const override;
    [[nodiscard]] int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    [[nodiscard]] int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    [[nodiscard]] QModelIndex mapToSource(const QModelIndex &proxyIndex) const override;
    [[nodiscard]] QModelIndex mapFromSource(const QModelIndex &sourceIndex) const override;
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

signals:
    /** @brief The sort column or its direction changed. */
    void sortChanged();

private:
    /** @brief Does nothing. The constructor sets the only source. */
    // NOLINTNEXTLINE(misc-override-with-different-visibility): private, so that no caller can change the source.
    void setSourceModel(QAbstractItemModel *sourceModel) final;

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

    /** @brief The mapping between the source rows and the rows of the LogTable. */
    [[nodiscard]] DirectRowMapping RowMapping() const;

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

    /** @brief Follows the signals of the source. */
    void ConnectSource();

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

    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    const RowOrderProxyModel &mRowOrder;
    LogModel &mLogModel;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)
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
};

/**
 * @brief Finds the row to jump to for a time.
 *
 * With rows in the order of their arrival, that is the earliest shown row at or after the time. With rows sorted by the
 * user, it is the first such row on the screen.
 *
 * @param proxy The shown rows.
 * @param column The column with the times of the rows.
 * @param time Microseconds since the epoch.
 * @return The row in the LogModel, or -1 if no shown row is that late.
 */
[[nodiscard]] int FindRowAtOrAfter(const LogFilterModel &proxy, int column, std::int64_t time);

} // namespace logapp
