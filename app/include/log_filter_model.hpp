#pragma once

#include "log_model.hpp"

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

/// Row-projection proxy. Holds a `vector<int>` mapping proxy rows to
/// source rows and rebuilds it from scratch on filter / sort changes.
/// Replaces `QSortFilterProxyModel` to skip the per-row `QModelIndex`
/// / `QVariant` round-trip: `RebuildAcceptedRows` evaluates
/// `loglib::RowPredicate`s straight against `loglib::LogTable`, and
/// `sort()` permutes the map via a `loglib::RowOrdering`, which
/// builds its own enumeration ranks.
class LogFilterModel : public QAbstractProxyModel
{
    Q_OBJECT

public:
    explicit LogFilterModel(QObject *parent = nullptr);
    ~LogFilterModel() override;

    /// Bind the `LogModel` whose `LogTable` predicates evaluate against.
    /// Required before installing any filter rule.
    ///
    /// Call order after `setSourceModel`:
    ///   1. `setSourceModel(newChain)` -- clears rules, model, rank cache.
    ///   2. `SetLogModel(newLogModel)` -- rebind table pointer.
    ///   3. `SetFilterExpression(newExpression)` -- (optional) reinstall.
    ///
    /// Installing rules without a `LogModel` asserts in debug and rejects
    /// every row in release.
    void SetLogModel(LogModel *logModel);

    void setSourceModel(QAbstractItemModel *sourceModel) override;

    /// Sentinel `hits` value meaning "return every match".
    static constexpr int UNLIMITED_HITS = -1;

    /// Build `Qt::MatchFlags` for an incremental find query.
    ///
    /// Single source of truth for find call sites: the match-type
    /// values in `Qt::MatchFlag` are alternatives (not bit-mask
    /// modifiers), so OR-ing `MatchContains` with `MatchWildcard` /
    /// `MatchRegularExpression` silently demotes to substring matching.
    /// Always sets `MatchWrap | MatchRecursive`; picks exactly one of
    /// regex / wildcard / contains based on the UI toggles.
    [[nodiscard]] static Qt::MatchFlags ComposeFindFlags(bool wildcards, bool regularExpressions);

    /// Find proxy-coord rows whose cell matches @p value under @p role.
    /// Returns up to @p hits matches. `hits` must be either
    /// `UNLIMITED_HITS` (all) or `>= 1`; `0` is rejected via
    /// `Q_ASSERT` because the stop-condition `size < hits` would
    /// otherwise silently stop after the first match.
    QList<QModelIndex> MatchRow(
        const QModelIndex &start,
        int role,
        const QVariant &value,
        int hits = 1,
        Qt::MatchFlags flags = Qt::MatchStartsWith | Qt::MatchWrap,
        bool forward = true,
        int skipFirstN = 0
    ) const;

    /// Callback for `ForEachMatchingRow`, invoked once per matching
    /// proxy-coord row. Return `true` to continue, `false` to stop.
    /// Only the first matching column per row is reported, matching
    /// `MatchRow`.
    using MatchRowCallback = std::function<bool(const QModelIndex &proxyIndex)>;

    /// Iterate matching proxy-coord rows via a callback instead of
    /// building a `QList<QModelIndex>`. Same probe semantics as
    /// `MatchRow`, but avoids the O(matches) list allocation when
    /// the caller only accumulates aggregates. `MatchRow` is a thin
    /// wrapper on top of this.
    void ForEachMatchingRow(
        const QModelIndex &start,
        int role,
        const QVariant &value,
        Qt::MatchFlags flags,
        bool forward,
        int skipFirstN,
        const MatchRowCallback &onMatch
    ) const;

    /// Replace the active filter expression and rebuild the row
    /// map. Callers own recompilation on every mutation.
    void SetFilterExpression(loglib::CompiledFilterExpression expression);

    /// Test-only: install a flat rule list as a top-level `And`.
    /// Empty list installs match-all. Kept for tests predating the
    /// boolean-expression rewrite.
    void SetFilterRules(std::vector<loglib::RowPredicate> rules);

    /// Test-only inspection of the compiled expression.
    [[nodiscard]] const loglib::CompiledFilterExpression &FilterExpressionForTest() const noexcept
    {
        return mCompiledExpression;
    }

    /// Drop the cached `loglib::RowOrdering`; lazily rebuilt on next sort.
    /// `MainWindow` calls this on `enumColumnsChanged(Demoted)`.
    void InvalidateOrdering();

    /// Rebuild the row map if the rows are sorted by @p column.
    /// `MainWindow` calls this when the type of the column changed:
    /// a `Type::Level` column sorts by severity and an enumeration by
    /// text, so the current order may be wrong.
    void ResortIfSortedBy(int column);

    /// True if the installed filter tests @p column, in source coords.
    [[nodiscard]] bool FiltersByColumn(int column) const;

    /// Active sort column (source coords); `-1` if no user sort is
    /// installed. Pairs with `SortOrder()` for the session-save
    /// mirror.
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

    /// Deprecated no-op. The proxy reads slot types directly via
    /// `loglib::RowOrdering`, so the sort role is ignored. Kept so
    /// existing tests / benchmarks compile.
    [[deprecated("LogFilterModel sorts via loglib::RowOrdering; sort role is ignored")]] void setSortRole(int /*role*/)
    {
    }

#ifdef LOGAPP_BUILD_TESTING
    /// True while a `loglib::RowOrdering` is cached. Used by cache-lifecycle tests.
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

    /// Walk the proxy chain from a `sourceModel()`-coords index down to
    /// the underlying `LogTable` row. `-1` if no `LogModel` is bound
    /// or the chain doesn't terminate at it.
    [[nodiscard]] int SourceIndexToLogRow(QModelIndex sourceIdx) const;

    /// Row-overload of `SourceIndexToLogRow`. `-1` on failure.
    [[nodiscard]] int SourceRowToLogRow(int sourceRow) const;

    /// Inverse of `SourceRowToLogRow`: lift a `LogTable` row up to
    /// `sourceModel()` coords by walking `mProxyChainAbove` via
    /// `mapFromSource`. Used to map `FilterAcceptedRows`'s log-coord
    /// output back to source coords. `-1` if any proxy hides the row.
    [[nodiscard]] int LogRowToSourceRow(int logRow) const;

    /// Predicate evaluation for one source-coords row.
    [[nodiscard]] bool MatchesRulesAtSourceRow(int sourceRow) const;

    /// Compare two source-coords rows under the active sort column /
    /// order. Ties fall back to source-row index for determinism.
    [[nodiscard]] bool LessThanSourceRows(int leftSource, int rightSource) const;

    /// Refresh `mAcceptedSourceRows` from the current source + rules,
    /// re-apply any active sort, and emit `layoutAboutToBeChanged` /
    /// `layoutChanged` with a persistent-index remap so views keep
    /// their selection.
    void RebuildAcceptedRows();

    /// Refresh `mAcceptedSourceRows` only -- no layout emit, no
    /// persistent-index work. Shared by `RebuildAcceptedRows`,
    /// `OnSourceModelReset`, and `OnSourceLayoutChanged` so all three
    /// go through `loglib::FilterAcceptedRows`'s parallel pass.
    void RecomputeAcceptedRows();

    /// Re-permute `mAcceptedSourceRows` for the active sort column /
    /// order. No structural emit; caller brackets with layout signals.
    void ApplySortPermutation();

    /// Rebuild `mSourceRowToProxyRow` so `mapFromSource` is O(1).
    void RebuildReverseIndex();

    /// Disconnect from the previous source and connect to the current one.
    void RewireSourceConnections();

    /// Rebuild `mProxyChainAbove` by walking downward from `sourceModel()`
    /// through `QAbstractProxyModel::sourceModel` until a non-proxy
    /// (the `LogModel`). Empty when `sourceModel() == mLogModel`.
    void RebuildProxyChainCache();

    /// Capture `persistentIndexList()` and the source row/column each
    /// entry maps to so a follow-up rebuild can remap them via
    /// `RemapPersistentIndicesForRebuild`. Caller must have emitted
    /// `layoutAboutToBeChanged` first.
    void SnapshotPersistentIndices();

    /// Replace the snapshotted persistent indices with their
    /// post-rebuild equivalents. Pairs with `SnapshotPersistentIndices`.
    void RemapPersistentIndicesForRebuild();

    /// The ordering for the current sort column and direction, or null when no sort is installed or the column does
    /// not exist. Builds a new one when there is none, the column or direction changed, or the enumeration dictionary
    /// of the column grew, so a sort never sees stale ranks.
    [[nodiscard]] const loglib::RowOrdering *CurrentOrdering() const;

    LogModel *mLogModel = nullptr;
    loglib::CompiledFilterExpression mCompiledExpression;

    /// Source-coord row indices in proxy-display order. Ascending
    /// without an active sort; holds the sort permutation otherwise.
    /// `mapToSource(P)` returns `sourceModel()->index(mAcceptedSourceRows[P], ...)`.
    std::vector<int> mAcceptedSourceRows;

    /// Reverse index: `mSourceRowToProxyRow[srcRow] == proxyRow` for
    /// visible rows, `INVISIBLE_SOURCE_ROW` otherwise. Resized whenever
    /// the source row count changes.
    static constexpr int INVISIBLE_SOURCE_ROW = -1;
    std::vector<int> mSourceRowToProxyRow;

    /// Active sort column in source coords. `-1` means "no user sort";
    /// `mAcceptedSourceRows` then stays in ascending source-row order.
    int mSortColumn = -1;
    Qt::SortOrder mSortOrder = Qt::AscendingOrder;

    /// Tracks whether `OnSourceColumnsAboutToBeMoved` successfully
    /// opened a `beginMoveColumns` pair, so `OnSourceColumnsMoved`
    /// only calls `endMoveColumns` when there's a matching `begin`.
    bool mInSourceColumnMove = false;

    /// Snapshots taken between `layoutAboutToBeChanged` and
    /// `layoutChanged`. The proxy-side index pins what the view holds;
    /// the source-side `QPersistentModelIndex` pins the underlying
    /// entity. Storing the source side persistently (not as a bare row
    /// number) lets it follow the entity through source-layout
    /// reorders -- e.g. `RowOrderProxyModel::SetReversed`. Pinned by
    /// `TestNewestFirstReversalPreservesFilterModelSelection`.
    QList<QPersistentModelIndex> mPersistentIndexSnapshot;
    QList<QPersistentModelIndex> mPersistentSourceIndexSnapshot;

    /// The ordering of the current sort. Cleared by `SetLogModel`, `setSourceModel`, `OnSourceModelReset` and
    /// `InvalidateOrdering`; `CurrentOrdering` rebuilds it when it is outdated. Mutable so const sort-time helpers can
    /// fill it lazily.
    mutable std::optional<loglib::RowOrdering> mOrdering;

    /// Signal connections to the current source. Refreshed by `setSourceModel`.
    std::vector<QMetaObject::Connection> mSourceConnections;

    /// Proxy chain above `LogModel`, ordered LogModel -> sourceModel.
    /// `LogRowToSourceRow` walks this via `mapFromSource`. Empty when
    /// `sourceModel() == mLogModel` (test wiring). Cached so we don't
    /// repeat the downward walk per call.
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
