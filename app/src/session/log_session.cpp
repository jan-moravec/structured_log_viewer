#include "session/log_session.hpp"

#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"

#include <Qt>

#include "session/session_history_manager.hpp"
#include "settings/regex_template_registry.hpp"
#include "theme/theme_control.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/query/filter_compile.hpp>

#include <QAbstractItemModel>
#include <QFileInfo>
#include <QFuture>
#include <QModelIndex>
#include <QPointer>
#include <QScopeGuard>
#include <QSettings>
#include <QString>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <utility>
#include <variant>

namespace
{

/** Whether a condition of the expression names a column that does not exist. */
// NOLINTNEXTLINE(misc-no-recursion): calls itself for the children of And, Or and Not
[[nodiscard]] bool HasUnresolvedLeaves(
    const loglib::FilterExpression &expression, const std::vector<loglib::Column> &columns
)
{
    return std::visit(
        // NOLINTBEGIN(misc-no-recursion): the visitor recurses back through HasUnresolvedLeaves
        // for And/Or/Not; the recursion is structural and bounded by the parse-tree depth.
        [&columns]<class N>(const N &node) -> bool {
            if constexpr (std::is_same_v<N, loglib::FilterExpression::Leaf>)
            {
                return !loglib::FindColumnByKeys(node.condition.columnKeys, columns).has_value();
            }
            else if constexpr (
                std::is_same_v<N, loglib::FilterExpression::And> || std::is_same_v<N, loglib::FilterExpression::Or>
            )
            {
                return std::ranges::any_of(node.children, [&columns](const loglib::FilterExpression &child) {
                    return HasUnresolvedLeaves(child, columns);
                });
            }
            else if constexpr (std::is_same_v<N, loglib::FilterExpression::Not>)
            {
                if (node.child == nullptr)
                {
                    return false;
                }
                return HasUnresolvedLeaves(*node.child, columns);
            }
            else
            {
                return false;
            }
        },
        // NOLINTEND(misc-no-recursion)
        expression.node
    );
}

/**
 * Whether the installed filter already finds every selected value in the dictionary, so that a grown dictionary cannot
 * improve it.
 */
[[nodiscard]] bool EnumFilterFullyResolved(const LogModel &model, const loglib::FilterCondition &condition)
{
    const auto *selection = std::get_if<loglib::EnumerationCondition>(&condition.test);
    if (selection == nullptr)
    {
        return true;
    }
    const auto &columns = model.Layout().Columns();
    const std::optional<std::size_t> column = loglib::FindColumnByKeys(condition.columnKeys, columns);
    if (!column.has_value())
    {
        // Without a column the filter does nothing.
        return true;
    }
    const loglib::EnumDictionary *dictionary = model.Table().ResolveEnumColumn(*column).dictionary;
    if (dictionary == nullptr)
    {
        return false;
    }
    // The name of a level selects all its spellings, and a new value may be one of them.
    if (columns[*column].type == loglib::ColumnType::Level)
    {
        return false;
    }
    return std::ranges::all_of(selection->values, [dictionary](const std::string &value) {
        return dictionary->Find(value) != loglib::INVALID_ENUM_VALUE_ID;
    });
}

/**
 * The parts of an expression that the Filters menu cannot list, which are the top-level parts that are not a single
 * condition. An edit of a listed filter has to keep them.
 */
[[nodiscard]] std::vector<loglib::FilterExpression> AdvancedParts(const loglib::FilterExpression &expression)
{
    const auto isAdvanced = [](const loglib::FilterExpression &part) {
        return !std::holds_alternative<loglib::FilterExpression::Leaf>(part.node);
    };
    std::vector<loglib::FilterExpression> parts;
    if (const auto *root = std::get_if<loglib::FilterExpression::And>(&expression.node); root != nullptr)
    {
        std::ranges::copy_if(root->children, std::back_inserter(parts), isAdvanced);
    }
    else if (isAdvanced(expression))
    {
        parts.push_back(expression);
    }
    return parts;
}

} // namespace

SessionInstanceId SessionInstanceId::Next() noexcept
{
    // Process-scoped monotonic counter. `1` is the first valid id so
    // a default-constructed `SessionInstanceId{}` remains the
    // sentinel "no session".
    static std::atomic<Value> counter{0};
    return SessionInstanceId{counter.fetch_add(1, std::memory_order_relaxed) + 1};
}

LogSession::LogSession(
    ThemeControl *theme,
    SessionHistoryManager *historyManager,
    RegexTemplateRegistry *regexTemplateRegistry,
    QObject *parent,
    const DiagnosticsLoggers &loggers,
    SessionInstanceId id
)
    : QObject(parent),
      mTheme(theme),
      mHistoryManager(historyManager),
      mRegexTemplateRegistry(regexTemplateRegistry),
      // Dependencies must exist before the model and proxy chain.
      mAnchors(new AnchorManager(this)),
      mHighlights(new HighlightRuleSet(this)),
      mModel(new LogModel(this, theme, mAnchors, mHighlights)),
      mRowOrderProxyModel(new RowOrderProxyModel(this)),
      mSortFilterProxyModel(new LogFilterModel(this))
{
    mInstanceId = id.isValid() ? id : SessionInstanceId::Next();
    mAppLogger = loggers.app.with({loglib::field::SESSION, mInstanceId.value()});
    mLogger = loggers.loglib.with({loglib::field::SESSION, mInstanceId.value()});
    mModel->SetLogger(mAppLogger);
    mRowOrderProxyModel->setSourceModel(mModel);
    mSortFilterProxyModel->setSourceModel(mRowOrderProxyModel);
    mSortFilterProxyModel->SetLogModel(mModel);
    ConnectModel();
}

void LogSession::ConnectModel()
{
    // The proxies were connected to the model first, so a slot here sees them up to date.
    connect(mModel, &QAbstractItemModel::rowsInserted, this, [this](const QModelIndex &, int first, int last) {
        if (first < 0 || last < first)
        {
            return;
        }
        mHighlights->OnRowsAppended(mModel->Table(), static_cast<std::size_t>(first), static_cast<std::size_t>(last));
    });
    // Retention removes the oldest rows before it adds new ones. The match of every row is found by its position.
    connect(mModel, &QAbstractItemModel::rowsRemoved, this, [this](const QModelIndex &, int first, int last) {
        if (first < 0 || last < first)
        {
            return;
        }
        mHighlights->OnRowsEvicted(static_cast<std::size_t>(first), static_cast<std::size_t>(last));
    });
    connect(mModel, &QAbstractItemModel::modelReset, this, [this]() { mHighlights->ClearMatches(); });
    // New columns can resolve previously unmatched highlight keys.
    const auto rebindHighlights = [this] { mHighlights->RebindColumns(mModel->Layout().Columns(), &mModel->Table()); };
    connect(mModel, &QAbstractItemModel::columnsInserted, this, rebindHighlights);
    // The rules hold column positions and look at column types, so both changes make them stale.
    connect(mModel, &QAbstractItemModel::columnsMoved, this, rebindHighlights);
    connect(mModel, &LogModel::enumColumnsChanged, this, rebindHighlights);
    // The source of a stream with auto-detection is saved with the format that was found.
    connect(mModel, &LogModel::streamFormatDetected, this, [this](const loglib::FormatSpec &detected) {
        if (mCurrentSource.has_value())
        {
            mCurrentSource->format = detected;
        }
    });

    // The matches are positions in the filtered and sorted rows.
    connect(mSortFilterProxyModel, &QAbstractItemModel::rowsInserted, this, &LogSession::InvalidateFindMatches);
    connect(mSortFilterProxyModel, &QAbstractItemModel::rowsRemoved, this, &LogSession::InvalidateFindMatches);
    connect(mSortFilterProxyModel, &QAbstractItemModel::layoutChanged, this, &LogSession::InvalidateFindMatches);
    connect(mSortFilterProxyModel, &QAbstractItemModel::modelReset, this, &LogSession::InvalidateFindMatches);
    connect(mSortFilterProxyModel, &QAbstractItemModel::columnsInserted, this, &LogSession::InvalidateFindMatches);
    connect(mSortFilterProxyModel, &QAbstractItemModel::columnsRemoved, this, &LogSession::InvalidateFindMatches);
    connect(mSortFilterProxyModel, &QAbstractItemModel::columnsMoved, this, &LogSession::InvalidateFindMatches);
    connect(
        mSortFilterProxyModel,
        &QAbstractItemModel::dataChanged,
        this,
        [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
            if (!LogModel::IsStyleOnlyRoleChange(roles))
            {
                InvalidateFindMatches();
            }
        }
    );

    connect(mModel, &LogModel::lineCountChanged, this, &LogSession::OnLineCountChanged);
    connect(mModel, &LogModel::errorCountChanged, this, &LogSession::SetStreamingErrorCount);
    connect(mModel, &LogModel::rotationDetected, this, &LogSession::TriggerRotationFlash);
    connect(mModel, &LogModel::sourceStatusChanged, this, [this](loglib::SourceStatus status) {
        // It stays set until the source is back, so the status keeps saying that it is unavailable.
        SetSourceWaiting(status == loglib::SourceStatus::Waiting);
    });

    // A compiled filter holds column positions, so it has to follow new and moved columns.
    connect(mModel, &QAbstractItemModel::columnsInserted, this, [this] {
        if (mFilterMissesColumns)
        {
            CompileExpression();
        }
    });
    connect(mModel, &QAbstractItemModel::columnsMoved, this, &LogSession::CompileExpression);
    connect(mModel, &LogModel::enumColumnsChanged, this, &LogSession::OnEnumColumnsChanged);
}

void LogSession::OnLineCountChanged(qsizetype count)
{
    SetStreamingLineCount(count);
    if (mMode == Mode::LiveTail && !mFirstStreamingBatchSeen && count > 0)
    {
        SetFirstStreamingBatchSeen(true);
        emit firstLiveRowsArrived();
    }
}

void LogSession::OnEnumColumnsChanged(EnumColumnsChangeReason reason, int columnIndex)
{
    // What has to be done depends on the reason:
    //   - Demoted: the cached pointer to the dictionary may dangle, or a Level column became an Enumeration. Drop the
    //     cached ranks and compile the filter again. Without a dictionary it compares text.
    //   - Promoted: the column got a dictionary. A filter compiled before that compares text, and compiling it again
    //     makes it fast. An Enumeration column that became Level needs it too, because the selected values now stand
    //     for levels.
    //   - Grew: the filter still works. Compiling it again only helps if one of its values was not in the dictionary.
    if (mApplyingEnumRebuild)
    {
        return;
    }
    mApplyingEnumRebuild = true;
    const auto guard = qScopeGuard([this] { mApplyingEnumRebuild = false; });

    const auto &columns = mModel->Layout().Columns();
    // A negative index means that any column may have changed.
    const auto isAffected = [columnIndex, &columns](const loglib::FilterCondition &condition) {
        if (!std::holds_alternative<loglib::EnumerationCondition>(condition.test))
        {
            return false;
        }
        if (columnIndex < 0)
        {
            return true;
        }
        const std::optional<std::size_t> resolved = loglib::FindColumnByKeys(condition.columnKeys, columns);
        return resolved.has_value() && std::cmp_equal(*resolved, columnIndex);
    };

    if (reason == EnumColumnsChangeReason::Demoted)
    {
        mSortFilterProxyModel->InvalidateOrdering();
    }

    const bool rebuild = std::ranges::any_of(mSimpleLeaves, [&](const auto &entry) {
        return isAffected(entry.second) &&
               (reason != EnumColumnsChangeReason::Grew || !EnumFilterFullyResolved(*mModel, entry.second));
    });
    // An advanced expression has no simple leaves, so ask the installed filter whether it tests the column.
    if (rebuild || (reason != EnumColumnsChangeReason::Grew && mSortFilterProxyModel->FiltersByColumn(columnIndex)))
    {
        CompileExpression();
    }
    else if (reason != EnumColumnsChangeReason::Grew)
    {
        mSortFilterProxyModel->ResortIfSortedBy(columnIndex);
    }
}

LogSession::~LogSession()
{
    // Qt requires each watched future to finish before its watcher is destroyed.
    DrainDecompressionWatcher();
    DrainExportWatcher();

    // Destroy dependents first so model back-pointers remain valid.
    delete mSortFilterProxyModel;
    mSortFilterProxyModel = nullptr;
    delete mRowOrderProxyModel;
    mRowOrderProxyModel = nullptr;
    delete mModel;
    mModel = nullptr;
    delete mHighlights;
    mHighlights = nullptr;
    delete mAnchors;
    mAnchors = nullptr;
}

SessionCloseDecision LogSession::CloseDecision() const noexcept
{
    if (!HasUnsavedChanges())
    {
        return SessionCloseDecision::Silent;
    }
    if (HasDirtyHighlightEditorDraft())
    {
        return SessionCloseDecision::Prompt;
    }
    if (ShouldAutoSaveAfterStreaming(EffectiveTerminalMode()))
    {
        return SessionCloseDecision::Autosave;
    }
    return SessionCloseDecision::Prompt;
}

SessionSourceMode LogSession::SourceMode() const noexcept
{
    if (!mCurrentSource.has_value())
    {
        return RestorableSessionUuid().isEmpty() ? SessionSourceMode::Empty : SessionSourceMode::ConfigOnly;
    }
    switch (mCurrentSource->kind)
    {
    case loglib::SourceDescriptor::Kind::Stdin:
        return SessionSourceMode::Stdin;
    case loglib::SourceDescriptor::Kind::NetworkStream:
        return SessionSourceMode::Network;
    case loglib::SourceDescriptor::Kind::File:
        break;
    }
    if (IsLiveTailSession())
    {
        return SessionSourceMode::LiveTailFile;
    }
    if (mDecompressionInFlight)
    {
        return ShouldApplyEmbeddedBundleConfig() ? SessionSourceMode::Bundle : SessionSourceMode::Compressed;
    }
    return mCurrentSource->locators.size() > 1 ? SessionSourceMode::MultiFile : SessionSourceMode::File;
}

SessionPresentationSnapshot LogSession::PresentationSnapshot() const
{
    SessionPresentationSnapshot snapshot;

    std::uint32_t ops = 0;
    if (mDecompressionInFlight)
    {
        ops |= static_cast<std::uint32_t>(SessionOperationState::Decompressing);
    }
    if (mExportInFlight)
    {
        ops |= static_cast<std::uint32_t>(SessionOperationState::Exporting);
    }
    const bool isNetwork =
        mCurrentSource.has_value() && mCurrentSource->kind == loglib::SourceDescriptor::Kind::NetworkStream;
    const bool isStdin = mCurrentSource.has_value() && mCurrentSource->kind == loglib::SourceDescriptor::Kind::Stdin;
    if (mSourceWaiting)
    {
        // Network producers report waiting only until the first bytes
        // arrive, so a waiting network source is a listener with no sender.
        if (isNetwork)
        {
            ops |= static_cast<std::uint32_t>(SessionOperationState::Listening);
        }
        else if (isStdin)
        {
            ops |= static_cast<std::uint32_t>(SessionOperationState::Disconnected);
        }
        else
        {
            ops |= static_cast<std::uint32_t>(SessionOperationState::SourceWaiting);
        }
    }
    if (mMode == Mode::Static && !mFirstStreamingBatchSeen)
    {
        // Live-tail startup is represented by Ingesting, not Parsing.
        ops |= static_cast<std::uint32_t>(SessionOperationState::Parsing);
    }
    if (mMode == Mode::LiveTail && !mSourceWaiting)
    {
        ops |= static_cast<std::uint32_t>(SessionOperationState::Ingesting);
    }
    if (mModel != nullptr)
    {
        const QtStreamingLogSink *sink = mModel->Sink();
        if (sink != nullptr && sink->IsPaused())
        {
            ops |= static_cast<std::uint32_t>(SessionOperationState::Paused);
        }
    }
    if (!mPendingPresentation.failureTitle.isEmpty() || !mPendingOpenErrors.empty())
    {
        ops |= static_cast<std::uint32_t>(SessionOperationState::Failed);
    }
    snapshot.operations = ops;

    const auto hasOp = [ops](SessionOperationState bit) { return (ops & static_cast<std::uint32_t>(bit)) != 0; };
    if (hasOp(SessionOperationState::Failed))
    {
        snapshot.statusSummary = tr("Failed");
    }
    else if (hasOp(SessionOperationState::Disconnected))
    {
        snapshot.statusSummary = tr("Disconnected");
    }
    else if (hasOp(SessionOperationState::Listening))
    {
        snapshot.statusSummary = tr("Listening");
    }
    else if (hasOp(SessionOperationState::Paused))
    {
        snapshot.statusSummary = tr("Paused");
    }
    else if (hasOp(SessionOperationState::Ingesting))
    {
        snapshot.statusSummary = tr("Ingesting");
    }
    else if (hasOp(SessionOperationState::Decompressing))
    {
        snapshot.statusSummary = tr("Decompressing");
    }
    else if (hasOp(SessionOperationState::Exporting))
    {
        snapshot.statusSummary = tr("Exporting");
    }
    else if (hasOp(SessionOperationState::Parsing))
    {
        snapshot.statusSummary = tr("Parsing");
    }
    else if (hasOp(SessionOperationState::SourceWaiting))
    {
        snapshot.statusSummary = tr("Waiting");
    }
    else
    {
        snapshot.statusSummary = tr("Idle");
    }

    // ------------------------------------------------------------------
    // Dirty state. The `filtersDirty` and `restorableInPlace` /
    // `ephemeralUnreproducible` flags follow the same taxonomy the
    // shell already uses in ``ShouldAutoSaveAfterStreaming`` and
    // ``RestorableSessionUuid``.
    // ------------------------------------------------------------------
    snapshot.dirty.filtersDirty = HasUnsavedChanges();
    if (mCurrentSource.has_value())
    {
        // Restorability requires a concrete file locator and non-tail mode.
        const auto &source = *mCurrentSource;
        const bool isFile = source.kind == loglib::SourceDescriptor::Kind::File;
        const bool hasLocators = !source.locators.empty();
        snapshot.dirty.restorableInPlace = isFile && hasLocators && mMode != Mode::LiveTail;
        // Stdin / network can't be reopened from a saved locator, and a
        // live-tail file source is not restore-safe either (would
        // silently downgrade to a static open). A File descriptor
        // with no locators is not "ephemeral" per se -- the caller
        // can retry the open -- so it maps to neither flag.
        snapshot.dirty.ephemeralUnreproducible = !isFile || (isFile && mMode == Mode::LiveTail);
    }

    // Keep full source text out of the compact tab label. File sources
    // use the same automatic name as Recent Sessions (`basename` or
    // `basename + N more`). Streaming display names cover network /
    // stdin producers. A workspace-restored placeholder can keep a
    // captured fallback name.
    if (mCurrentSource.has_value() && !mCurrentSource->locators.empty() &&
        mCurrentSource->kind == loglib::SourceDescriptor::Kind::File)
    {
        loglib::LogConfiguration named;
        named.source = mCurrentSource;
        snapshot.shortLabel = SessionHistoryManager::BuildLabel(named);
        snapshot.tooltip = QString::fromStdString(mCurrentSource->locators.front().path);
        snapshot.sourceLabel = snapshot.tooltip;
        if (snapshot.tooltip.isEmpty() && !mStreamingFileName.isEmpty())
        {
            snapshot.tooltip = mStreamingFileName;
            snapshot.sourceLabel = mStreamingFileName;
        }
    }
    else if (!mStreamingFileName.isEmpty())
    {
        snapshot.tooltip = mStreamingFileName;
        snapshot.sourceLabel = mStreamingFileName;
        const QString basename = QFileInfo(mStreamingFileName).fileName();
        // `QFileInfo::fileName` returns "" for a bare directory path
        // ("C:/logs/") or for a string that ends in a separator; fall
        // back to the seed so the tab title still shows *something*
        // rather than a mysterious empty label.
        snapshot.shortLabel = basename.isEmpty() ? mStreamingFileName : basename;
    }
    else if (mCurrentSource.has_value() && !mCurrentSource->locators.empty())
    {
        loglib::LogConfiguration named;
        named.source = mCurrentSource;
        snapshot.shortLabel = SessionHistoryManager::BuildLabel(named);
        snapshot.tooltip = snapshot.shortLabel;
        snapshot.sourceLabel = snapshot.shortLabel;
    }
    else if (!mFallbackTabLabel.isEmpty())
    {
        snapshot.shortLabel = mFallbackTabLabel;
        snapshot.tooltip = mFallbackTabLabel;
        snapshot.sourceLabel = mFallbackTabLabel;
    }

    if (!mCustomTabLabel.isEmpty())
    {
        snapshot.shortLabel = mCustomTabLabel;
        if (snapshot.tooltip.isEmpty())
        {
            snapshot.tooltip = mCustomTabLabel;
        }
        if (snapshot.sourceLabel.isEmpty())
        {
            snapshot.sourceLabel = mCustomTabLabel;
        }
    }

    // ------------------------------------------------------------------
    // Row counts / errors. Model may be null in unit-test fixtures
    // that build a bare `LogSession` without wiring services;
    // guard every deref.
    // ------------------------------------------------------------------
    if (mModel != nullptr)
    {
        snapshot.rowCount = static_cast<qsizetype>(mModel->rowCount());
    }
    if (mSortFilterProxyModel != nullptr)
    {
        snapshot.visibleRows = static_cast<qsizetype>(mSortFilterProxyModel->rowCount());
    }
    snapshot.errorCount = static_cast<qsizetype>(mStreamingErrorCount);
    snapshot.droppedErrors = static_cast<qsizetype>(mStreamingErrorsCut);

    // In-flight workers prevent mutation and require close handling.
    snapshot.mutationsAllowed = !mDecompressionInFlight && !mExportInFlight;
    snapshot.confirmBeforeClose = HasUnsavedChanges() || mDecompressionInFlight || mExportInFlight;

    return snapshot;
}

bool LogSession::IsBlank() const
{
    // A loaded configuration sets the source without opening it. Only an opened source leaves a mode behind.
    if (mCurrentSource.has_value() && (mMode != Mode::Idle || mLastTerminalMode != Mode::Idle))
    {
        return false;
    }
    const SessionPresentationSnapshot snapshot = PresentationSnapshot();
    return snapshot.operations == 0 && snapshot.rowCount == 0 && snapshot.errorCount == 0;
}

ThemeControl *LogSession::Theme() const noexcept
{
    return mTheme;
}

SessionHistoryManager *LogSession::HistoryManager() const noexcept
{
    return mHistoryManager;
}

RegexTemplateRegistry *LogSession::RegexTemplates() const noexcept
{
    return mRegexTemplateRegistry;
}

AnchorManager *LogSession::Anchors() const noexcept
{
    return mAnchors;
}

HighlightRuleSet *LogSession::Highlights() const noexcept
{
    return mHighlights;
}

LogModel *LogSession::Model() const noexcept
{
    return mModel;
}

RowOrderProxyModel *LogSession::RowOrderProxy() const noexcept
{
    return mRowOrderProxyModel;
}

LogFilterModel *LogSession::FilterProxy() const noexcept
{
    return mSortFilterProxyModel;
}

void LogSession::SetHighlightEditorDraft(std::optional<HighlightRulesEditorDraft> draft)
{
    const bool wasUnsaved = HasUnsavedChanges();
    mHighlightEditorDraft = std::move(draft);
    if (wasUnsaved == HasUnsavedChanges())
    {
        return;
    }
    emit filtersDirtyChanged(HasUnsavedChanges());
    emit presentationChanged();
}

void LogSession::ClearHighlightEditorDraft()
{
    SetHighlightEditorDraft(std::nullopt);
}

void LogSession::MarkFiltersDirty()
{
    if (mFiltersDirty)
    {
        return;
    }
    mFiltersDirty = true;
    emit filtersDirtyChanged(true);
    // Dirty state and `confirmBeforeClose` are both part of the
    // presentation snapshot; the shell's tab-strip / window-title
    // subscribers rely on the combined `presentationChanged` fan
    // so they don't have to listen to every state signal.
    emit presentationChanged();
}

void LogSession::ClearFiltersDirty()
{
    if (!mFiltersDirty)
    {
        return;
    }
    const bool wasUnsaved = HasUnsavedChanges();
    mFiltersDirty = false;
    if (wasUnsaved != HasUnsavedChanges())
    {
        emit filtersDirtyChanged(false);
        emit presentationChanged();
    }
}

void LogSession::SetPendingApplySortFromConfig(bool pending) noexcept
{
    mPendingApplySortFromConfig = pending;
}

void LogSession::AppendSimpleLeaf(loglib::FilterCondition condition)
{
    std::string id = QUuid::createUuid().toString().toStdString();
    mSimpleLeafOrder.push_back(id);
    mSimpleLeaves.insert_or_assign(std::move(id), std::move(condition));
}

void LogSession::EraseSimpleLeaf(const std::string &id)
{
    mSimpleLeaves.erase(id);
    std::erase(mSimpleLeafOrder, id);
}

void LogSession::SetFilter(const std::string &id, loglib::FilterCondition condition)
{
    EraseSimpleLeaf(id);
    mSimpleLeafOrder.push_back(id);
    mSimpleLeaves.insert_or_assign(id, std::move(condition));
    InstallExpression(AdvancedParts(mView.expression));
    MarkFiltersDirty();
}

void LogSession::RemoveFilter(const std::string &id)
{
    EraseSimpleLeaf(id);
    InstallExpression(AdvancedParts(mView.expression));
    MarkFiltersDirty();
}

void LogSession::ClearFilters()
{
    mSimpleLeaves.clear();
    mSimpleLeafOrder.clear();
    InstallExpression({});
    MarkFiltersDirty();
}

void LogSession::ResetFilters()
{
    mSimpleLeaves.clear();
    mSimpleLeafOrder.clear();
    InstallExpression({});
    ClearFiltersDirty();
}

void LogSession::SetFilterExpression(loglib::FilterExpression expression)
{
    mSimpleLeaves.clear();
    mSimpleLeafOrder.clear();

    const auto &columns = mModel->Layout().Columns();
    std::vector<loglib::FilterExpression> advanced;
    const auto addPart = [&](loglib::FilterExpression part) {
        const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&part.node);
        if (leaf == nullptr)
        {
            advanced.push_back(std::move(part));
            return;
        }
        // The query language accepts conditions that the filter editor cannot show, such as a text test on an
        // enumeration column. AdvancedParts skips a bare leaf, so wrap such a condition to keep it.
        if (ValidateFilterAgainstColumns(leaf->condition, mModel->Table()).has_value())
        {
            std::vector<loglib::FilterExpression> wrapped;
            wrapped.push_back(std::move(part));
            advanced.push_back(loglib::MakeAnd(std::move(wrapped)));
            return;
        }
        // The query names one key of the column. Take all of them, so that the filter still finds the column after one
        // of its keys is removed.
        loglib::FilterCondition condition = leaf->condition;
        if (const auto column = loglib::FindColumnByKeys(condition.columnKeys, columns); column.has_value())
        {
            condition.columnKeys = columns[*column].keys;
        }
        AppendSimpleLeaf(std::move(condition));
    };

    if (auto *root = std::get_if<loglib::FilterExpression::And>(&expression.node); root != nullptr)
    {
        for (loglib::FilterExpression &child : root->children)
        {
            addPart(std::move(child));
        }
    }
    else
    {
        addPart(std::move(expression));
    }
    InstallExpression(std::move(advanced));
    MarkFiltersDirty();
}

std::vector<FilterValidationFailure> LogSession::RestoreFilters()
{
    mSimpleLeaves.clear();
    mSimpleLeafOrder.clear();

    std::vector<FilterValidationFailure> dropped;
    const auto restoreLeaf = [&](const loglib::FilterExpression &part) {
        const auto *leaf = std::get_if<loglib::FilterExpression::Leaf>(&part.node);
        if (leaf == nullptr)
        {
            return;
        }
        if (auto failure = ValidateFilterAgainstColumns(leaf->condition, mModel->Table()); failure.has_value())
        {
            dropped.push_back(std::move(*failure));
            return;
        }
        AppendSimpleLeaf(leaf->condition);
    };
    if (const auto *root = std::get_if<loglib::FilterExpression::And>(&mView.expression.node); root != nullptr)
    {
        std::ranges::for_each(root->children, restoreLeaf);
    }
    else
    {
        restoreLeaf(mView.expression);
    }
    InstallExpression(AdvancedParts(mView.expression));
    ClearFiltersDirty();
    return dropped;
}

void LogSession::InstallExpression(std::vector<loglib::FilterExpression> advanced)
{
    loglib::FilterExpression::And root;
    root.children.reserve(mSimpleLeafOrder.size() + advanced.size());
    for (const std::string &id : mSimpleLeafOrder)
    {
        loglib::FilterExpression leaf;
        leaf.node = loglib::FilterExpression::Leaf{mSimpleLeaves.at(id)};
        root.children.push_back(std::move(leaf));
    }
    std::ranges::move(advanced, std::back_inserter(root.children));
    mView.expression.node = std::move(root);
    CompileExpression();
    emit filtersChanged();
}

void LogSession::CompileExpression()
{
    loglib::CompiledFilterExpression compiled = loglib::CompileFilter(mView.expression, mModel->Table());
    mFilterMissesColumns = HasUnresolvedLeaves(mView.expression, mModel->Layout().Columns());
    mSortFilterProxyModel->SetFilterExpression(std::move(compiled));
}

void LogSession::SetHighlightRules(std::vector<loglib::HighlightRule> rules)
{
    mView.highlightRules = std::move(rules);
    RestoreHighlightRules();
    MarkFiltersDirty();
}

void LogSession::RestoreHighlightRules()
{
    mHighlights->SetRules(mView.highlightRules, mModel->Layout().Columns(), &mModel->Table());
}

void LogSession::SetView(loglib::SessionView view)
{
    mView = std::move(view);
}

void LogSession::UpdateView()
{
    // While the sort of a loaded configuration waits for the rows, the table is still unsorted. Keep the loaded sort
    // then.
    const int sortColumn = mSortFilterProxyModel->SortColumn();
    if (sortColumn >= 0 || !mPendingApplySortFromConfig)
    {
        loglib::Sort sort;
        const auto &columns = mModel->Layout().Columns();
        if (sortColumn >= 0 && std::cmp_less(sortColumn, columns.size()))
        {
            sort.columnKeys = columns[static_cast<std::size_t>(sortColumn)].keys;
        }
        sort.direction = mSortFilterProxyModel->SortOrder() == Qt::DescendingOrder ? loglib::SortDirection::Descending
                                                                                   : loglib::SortDirection::Ascending;
        mView.sort = std::move(sort);
    }

    // The line numbers of a stream count from where it started, also for a followed file. After the session is opened
    // again, its anchors would mark other lines.
    mView.anchors = mAnchors->Entries();
    std::erase_if(mView.anchors, [this](const loglib::AnchorEntry &entry) {
        return mModel->IsStreamLocator(entry.pathKey);
    });
}

loglib::LogConfiguration LogSession::BuildConfiguration(std::optional<loglib::SourceDescriptor> source)
{
    UpdateView();
    loglib::LogConfiguration configuration;
    configuration.columns = mModel->Layout().Columns();
    configuration.view = mView;
    configuration.source = std::move(source);
    return configuration;
}

void LogSession::SetMode(Mode mode)
{
    if (mMode == mode)
    {
        return;
    }
    // Preserve the last active mode only when entering Idle.
    if (mode == Mode::Idle && mMode != Mode::Idle)
    {
        mLastTerminalMode = mMode;
    }
    mMode = mode;
    emit presentationChanged();
}

void LogSession::ResetMode()
{
    const bool changed = (mMode != Mode::Idle) || (mLastTerminalMode != Mode::Idle);
    mMode = Mode::Idle;
    mLastTerminalMode = Mode::Idle;
    if (changed)
    {
        emit presentationChanged();
    }
}

void LogSession::SetSessionSwitchInProgress(bool inProgress) noexcept
{
    mSessionSwitchInProgress = inProgress;
}

void LogSession::SetStreamingLineCount(qsizetype count) noexcept
{
    // `rowCount` on the snapshot is projected from the owned model
    // directly (`mModel->rowCount()`), so this scalar is a status-
    // bar mirror rather than a snapshot input. No presentation
    // signal here; the model's own `rowsInserted` is the source of
    // truth for row-count consumers.
    mStreamingLineCount = count;
}

void LogSession::SetStreamingErrorCount(qsizetype count)
{
    if (mStreamingErrorCount == count)
    {
        return;
    }
    mStreamingErrorCount = count;
    emit presentationChanged();
}

void LogSession::SetStreamingErrorsCut(std::size_t cut)
{
    if (mStreamingErrorsCut == cut)
    {
        return;
    }
    mStreamingErrorsCut = cut;
    emit presentationChanged();
}

void LogSession::SetFirstStreamingBatchSeen(bool seen)
{
    if (mFirstStreamingBatchSeen == seen)
    {
        return;
    }
    mFirstStreamingBatchSeen = seen;
    // Flips the `Parsing` operation bit (Static-loading-spinner
    // indicator) so the tab strip can clear its startup badge.
    emit presentationChanged();
}

void LogSession::SetSourceWaiting(bool waiting)
{
    if (mSourceWaiting == waiting)
    {
        return;
    }
    mSourceWaiting = waiting;
    // Flips the `SourceWaiting` op bit and (indirectly) the
    // `Ingesting` op bit for a live-tail session.
    emit presentationChanged();
}

void LogSession::TriggerRotationFlash()
{
    // Rising-edge fan: emit the boolean signal exactly once per
    // false -> true transition. Successive calls inside the same
    // active window refresh the deadline without re-emitting (the
    // shell's UpdateStreamingStatus is idempotent, but the extra
    // work / cache pressure are avoidable).
    const bool wasActive = mRotationFlashActive;
    mRotationFlashActive = true;
    if (!wasActive)
    {
        emit rotationFlashChanged(true);
    }
    // Invalidate an earlier timer when the flash window is refreshed.
    const std::uint64_t generation = ++mRotationFlashGeneration;
    // Guard the callback against session teardown.
    const QPointer<LogSession> origin(this);
    QTimer::singleShot(ROTATION_FLASH_DURATION_MS, this, [origin, generation]() {
        if (origin.isNull())
        {
            return;
        }
        auto *self = origin.data();
        if (!self->mRotationFlashActive)
        {
            return;
        }
        // A later `TriggerRotationFlash()` extended the window;
        // let ITS lambda be the one that eventually clears the
        // flash so the deadline actually reflects the last call.
        if (self->mRotationFlashGeneration != generation)
        {
            return;
        }
        self->mRotationFlashActive = false;
        emit self->rotationFlashChanged(false);
    });
}

void LogSession::SetStreamingFileName(QString fileName)
{
    if (mStreamingFileName == fileName)
    {
        return;
    }
    mStreamingFileName = std::move(fileName);
    // `shortLabel` / `tooltip` / `sourceLabel` on the snapshot
    // are all derived from this string; a change flips all three.
    emit presentationChanged();
}

void LogSession::ClearStreamingFileName()
{
    if (mStreamingFileName.isEmpty())
    {
        return;
    }
    mStreamingFileName.clear();
    emit presentationChanged();
}

void LogSession::SetFallbackTabLabel(QString label)
{
    if (mFallbackTabLabel == label)
    {
        return;
    }
    mFallbackTabLabel = std::move(label);
    emit presentationChanged();
}

void LogSession::SetCustomTabLabel(QString label)
{
    if (label.size() > MAX_TAB_LABEL_LENGTH)
    {
        label.truncate(MAX_TAB_LABEL_LENGTH);
    }
    if (mCustomTabLabel == label)
    {
        return;
    }
    mCustomTabLabel = std::move(label);
    emit presentationChanged();
}

void LogSession::ResetStreamingCountersAndFileName()
{
    // Coalesce every field-level change into a single
    // `presentationChanged` at the end so a session-switch does
    // not fan out six emits.
    const bool changed = !mStreamingFileName.isEmpty() || mStreamingLineCount != 0 || mStreamingErrorCount != 0 ||
                         mStreamingErrorsCut != 0 || mFirstStreamingBatchSeen || mSourceWaiting;
    mStreamingFileName.clear();
    mStreamingLineCount = 0;
    mStreamingErrorCount = 0;
    mStreamingErrorsCut = 0;
    mFirstStreamingBatchSeen = false;
    mSourceWaiting = false;
    if (changed)
    {
        emit presentationChanged();
    }
}

void LogSession::ResetStreamingProgress()
{
    // Coalesce per-file progress resets into one presentation update.
    const bool changed = mStreamingLineCount != 0 || mStreamingErrorCount != 0 || mFirstStreamingBatchSeen;
    mStreamingLineCount = 0;
    mStreamingErrorCount = 0;
    mFirstStreamingBatchSeen = false;
    mFollowsNewest = true;
    if (changed)
    {
        emit presentationChanged();
    }
}

void LogSession::SetCurrentSource(std::optional<loglib::SourceDescriptor> source)
{
    // Source has no equality operator, so value-bearing writes always fan out.
    const bool hadValue = mCurrentSource.has_value();
    mCurrentSource = std::move(source);
    const bool hasValue = mCurrentSource.has_value();
    if (hadValue || hasValue)
    {
        // `mode`, `dirty.restorableInPlace`, and
        // `dirty.ephemeralUnreproducible` all read the descriptor;
        // a change here can flip every one of them.
        emit presentationChanged();
    }
}

void LogSession::ResetCurrentSource()
{
    if (!mCurrentSource.has_value())
    {
        return;
    }
    mCurrentSource.reset();
    mFallbackTabLabel.clear();
    emit presentationChanged();
}

void LogSession::SetFileSource(loglib::FormatSpec format, std::string path, std::string key)
{
    loglib::SourceDescriptor source{
        .kind = loglib::SourceDescriptor::Kind::File,
        .format = std::move(format),
        .locators = {{.path = std::move(path), .key = std::move(key)}},
    };
    source.followRotationSiblings = ShouldAutoDetectRotationHistory();
    SetCurrentSource(std::move(source));
}

void LogSession::AddSourceFile(const std::string &path, const std::string &key)
{
    if (!mCurrentSource.has_value() || mCurrentSource->kind != loglib::SourceDescriptor::Kind::File ||
        loglib::ContainsPathKey(*mCurrentSource, key))
    {
        return;
    }
    loglib::AppendLocator(*mCurrentSource, path);
    emit presentationChanged();
}

void LogSession::ApplyRotationHistoryPreference(bool enabled)
{
    mDisableRotationHistoryOverride = false;
    if (mCurrentSource.has_value())
    {
        mCurrentSource->followRotationSiblings = enabled;
    }
}

void LogSession::SetPaused(bool paused)
{
    if (mModel == nullptr || !mModel->IsStreamingActive())
    {
        return;
    }
    if (paused)
    {
        mModel->Sink()->Pause();
    }
    else
    {
        mModel->Sink()->Resume();
    }
    emit presentationChanged();
}

void LogSession::StopStreaming()
{
    if (mModel == nullptr || !mModel->IsStreamingActive())
    {
        return;
    }
    mModel->StopAndKeepRows();
    // The model can report the end before the paused rows are flushed, so the pause is over only now.
    emit presentationChanged();
}

void LogSession::SetPendingOpenFiles(QStringList files)
{
    mPendingOpenFiles = std::move(files);
}

void LogSession::AppendPendingOpenFiles(QStringList files)
{
    mPendingOpenFiles.append(std::move(files));
}

QString LogSession::TakeNextPendingOpenFile()
{
    return mPendingOpenFiles.takeFirst();
}

void LogSession::ClearPendingOpenFiles()
{
    mPendingOpenFiles.clear();
}

void LogSession::AddPendingOpenError(std::string error)
{
    mPendingOpenErrors.push_back(std::move(error));
}

std::vector<std::string> LogSession::TakePendingOpenErrors() noexcept
{
    return std::exchange(mPendingOpenErrors, {});
}

void LogSession::ClearPendingOpenErrors() noexcept
{
    mPendingOpenErrors.clear();
}

void LogSession::ClearPendingOpenQueues() noexcept
{
    mPendingOpenFiles.clear();
    mPendingOpenErrors.clear();
}

void LogSession::ResetParseErrorLog() noexcept
{
    // Reset the first-batch latch together with the stored errors.
    mParseErrorLog.batches.clear();
    mParseErrorLog.droppedCount = 0;
    mParseErrorLog.hasSeenFirstBatch = false;
}

void LogSession::SetParseErrorLog(SessionParseErrorLog log) noexcept
{
    mParseErrorLog = std::move(log);
}

void LogSession::AppendParseErrors(QString title, QString source, const std::vector<loglib::ParseError> &errors)
{
    if (errors.empty())
    {
        return;
    }
    mParseErrorLog.Append({.title = std::move(title), .source = std::move(source), .errors = errors});
    mParseErrorLog.hasSeenFirstBatch = true;
}

void LogSession::ClearParseErrors() noexcept
{
    mParseErrorLog.batches.clear();
    mParseErrorLog.droppedCount = 0;
}

void LogSession::SetFindQuery(SessionFindQueryState query) noexcept
{
    mFindQuery = std::move(query);
}

void LogSession::SetFindMatchCache(FindMatchCache cache) noexcept
{
    mFindMatchCache = std::move(cache);
}

void LogSession::InvalidateFindMatches()
{
    mFindMatchCache.reset();
    emit findMatchesOutdated();
}

void LogSession::SetHistogramState(SessionHistogramState state) noexcept
{
    mHistogramState = state;
}

void LogSession::SetRecordDetailPin(SessionRecordDetailPin pin) noexcept
{
    mRecordDetailPin = std::move(pin);
}

void LogSession::SetAnchorsSelection(SessionAnchorsSelection selection) noexcept
{
    mAnchorsSelection = std::move(selection);
}

void LogSession::SetPendingLiveTailPromotion(QString primary, std::size_t retention)
{
    mPendingLiveTailPrimary = std::move(primary);
    mPendingLiveTailRetention = retention;
}

void LogSession::ClearPendingLiveTailPromotion() noexcept
{
    mPendingLiveTailPrimary.clear();
    mPendingLiveTailRetention = 0;
}

std::pair<QString, std::size_t> LogSession::TakePendingLiveTailPromotion() noexcept
{
    std::pair<QString, std::size_t> promoted{std::move(mPendingLiveTailPrimary), mPendingLiveTailRetention};
    mPendingLiveTailPrimary.clear();
    mPendingLiveTailRetention = 0;
    return promoted;
}

void LogSession::SetDisableRotationHistoryOverride(bool disable) noexcept
{
    mDisableRotationHistoryOverride = disable;
}

void LogSession::SetLastRotationExpansion(QStringList originalInputs, bool wasLiveTail)
{
    mLastRotationExpansionOriginalInputs = std::move(originalInputs);
    mLastRotationExpansionWasLiveTail = wasLiveTail;
}

void LogSession::ClearRotationExpansionUndoState() noexcept
{
    mLastRotationExpansionOriginalInputs.clear();
    mLastRotationExpansionWasLiveTail = false;
}

void LogSession::SetAutoSaveUuid(QString uuid)
{
    mAutoSaveUuid = std::move(uuid);
}

void LogSession::SetAutoSaveUuidPublished(bool published) noexcept
{
    mAutoSaveUuidPublished = published;
}

void LogSession::ClearAutoSaveUuid() noexcept
{
    mAutoSaveUuid.clear();
    mAutoSaveUuidPublished = false;
}

void LogSession::DetachAutoSaveUuid()
{
    if (mAutoSaveUuid.isEmpty())
    {
        return;
    }
    // Skip the cross-process Remove when we never published; saves
    // a lock acquisition on the common closeEvent path.
    if (mAutoSaveUuidPublished)
    {
        SessionHistoryManager::RemoveOpenWindowUuid(mAutoSaveUuid);
    }
    mAutoSaveUuid.clear();
    mAutoSaveUuidPublished = false;
}

bool LogSession::ShouldAutoSaveAfterStreaming(Mode justFinishedMode) const noexcept
{
    if (!loglib::HasLocators(mCurrentSource))
    {
        // No source -> can't be reopened from Recent Sessions.
        return false;
    }
    // `HasLocators` already gated `has_value`; clang-tidy's optional
    // analyser cannot trace through the helper.
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
    const auto &source = *mCurrentSource;
    if (source.kind != loglib::SourceDescriptor::Kind::File)
    {
        // Network streams: locator is a producer URI, not a path.
        return false;
    }
    if (justFinishedMode == Mode::LiveTail)
    {
        // Live-tail completions stay out of the close autosave path so
        // a dirty tail still prompts. Quit persistence uses
        // `CanPersistRestorableSnapshot()` and restores the file statically.
        return false;
    }
    return true;
}

bool LogSession::CanPersistRestorableSnapshot() const noexcept
{
    if (mHistoryManager == nullptr)
    {
        return false;
    }
    if (!mCurrentSource.has_value())
    {
        return !mAutoSaveUuid.isEmpty();
    }
    const auto &source = *mCurrentSource;
    if (source.kind != loglib::SourceDescriptor::Kind::File)
    {
        return false;
    }
    return !source.locators.empty();
}

bool LogSession::ShouldAutoDetectRotationHistory() const
{
    if (mDisableRotationHistoryOverride)
    {
        return false;
    }
    const QSettings settings;
    return settings.value(QStringLiteral("ui/autoDetectRotatedHistory"), true).toBool();
}

bool LogSession::EffectiveAutoDetectRotationHistory() const
{
    if (!ShouldAutoDetectRotationHistory())
    {
        return false;
    }
    return !mCurrentSource.has_value() || mCurrentSource->followRotationSiblings;
}

QString LogSession::RestorableSessionUuid() const noexcept
{
    // Worth fan-restoring iff (a) a uuid is pinned, and (b) the
    // session is round-trippable. Mirrors `ShouldAutoSaveSession`
    // gates, with one difference: a pinned-uuid window with no
    // source (configuration-only restore) is still restorable
    // because the user explicitly clicked that recents entry.
    if (mAutoSaveUuid.isEmpty())
    {
        return {};
    }
    // No source permits a columns-only restore; an empty file descriptor does not.
    if (!mCurrentSource.has_value())
    {
        // Pinned uuid + no source = columns-only restore.
        return mAutoSaveUuid;
    }
    const auto &source = *mCurrentSource;
    if (source.kind != loglib::SourceDescriptor::Kind::File)
    {
        // Stream sources cannot be re-bound from a saved locator.
        return {};
    }
    if (source.locators.empty())
    {
        // File descriptor with no locators is a partially-torn-down
        // state, not a "columns-only" open; drop the uuid so the
        // shell falls back to the empty-window path rather than
        // asking the loader to re-open nothing.
        return {};
    }
    return mAutoSaveUuid;
}

void LogSession::SetApplyEmbeddedBundleConfigForPath(QString bundlePath)
{
    // The gate is boolean-valued from the snapshot's perspective
    // (`Bundle` mode fires when the path is non-empty); an
    // empty-to-empty or non-empty-to-different-non-empty write
    // never crosses that boundary, so only a "was set / is set"
    // transition should fan a `presentationChanged` out.
    const bool wasSet = !mApplyEmbeddedBundleConfigForPath.isEmpty();
    mApplyEmbeddedBundleConfigForPath = std::move(bundlePath);
    const bool isSet = !mApplyEmbeddedBundleConfigForPath.isEmpty();
    if (wasSet != isSet)
    {
        emit presentationChanged();
    }
}

void LogSession::ClearApplyEmbeddedBundleConfig()
{
    if (mApplyEmbeddedBundleConfigForPath.isEmpty())
    {
        return;
    }
    mApplyEmbeddedBundleConfigForPath.clear();
    emit presentationChanged();
}

void LogSession::BeginDecompression(QString originalPath, qint64 totalBytes)
{
    mDecompressionStopSource = loglib::StopSource{};
    ReportDecompressionProgress(0, totalBytes);
    mDecompressionOriginalPath = std::move(originalPath);
    mDecompressionStartedAt = std::chrono::steady_clock::now();
    ++mDecompressionGeneration;
    mDecompressionInFlight = true;
    emit presentationChanged();
}

void LogSession::EndDecompression()
{
    mDecompressionOriginalPath.clear();
    if (!mDecompressionInFlight)
    {
        return;
    }
    mDecompressionInFlight = false;
    emit presentationChanged();
}

bool LogSession::CancelDecompression()
{
    const bool wasInFlight = mDecompressionInFlight;
    // Ending first makes the finish handler ignore this worker.
    EndDecompression();
    if (wasInFlight)
    {
        ClearApplyEmbeddedBundleConfig();
    }
    mDecompressionStopSource.RequestStop();
    DrainDecompressionWatcher();
    return wasInFlight;
}

void LogSession::ReportDecompressionProgress(qint64 bytesIn, qint64 totalBytes) noexcept
{
    // Relaxed: the display only needs a recent value.
    mDecompressionBytesIn.storeRelaxed(bytesIn);
    mDecompressionTotalBytesIn.storeRelaxed(totalBytes);
}

void LogSession::RequestOperationStop() noexcept
{
    // Every operation starts with a fresh stop source, so a request to an idle one is lost.
    mDecompressionStopSource.RequestStop();
    mExportStopSource.RequestStop();
}

LogSession::DecompressionWatcher *LogSession::EnsureDecompressionWatcher()
{
    // Session parentage ties watcher lifetime to the operation owner.
    if (mDecompressionWatcher == nullptr)
    {
        mDecompressionWatcher = new DecompressionWatcher(this);
    }
    return mDecompressionWatcher;
}

void LogSession::DrainDecompressionWatcher() noexcept
{
    if (mDecompressionWatcher == nullptr)
    {
        return;
    }
    try
    {
        mDecompressionWatcher->waitForFinished();
        if (mDecompressionWatcher->future().isValid())
        {
            (void)mDecompressionWatcher->result();
        }
    }
    catch (...) // NOLINT(bugprone-empty-catch)
    {
        // Cancellation and decode errors are consumed by the closer.
    }
    mDecompressionWatcher->setFuture(QFuture<OpenResult>{});
}

LogSession::ExportWatcher *LogSession::EnsureExportWatcher()
{
    if (mExportWatcher == nullptr)
    {
        mExportWatcher = new ExportWatcher(this);
    }
    return mExportWatcher;
}

void LogSession::DrainExportWatcher() noexcept
{
    if (mExportWatcher == nullptr)
    {
        return;
    }
    try
    {
        mExportWatcher->waitForFinished();
    }
    catch (...) // NOLINT(bugprone-empty-catch)
    {
        // Whoever cancels an export is not interested in how it failed.
    }
    mExportWatcher->setFuture(QFuture<void>{});
}

void LogSession::BeginExport(ExportDetails details)
{
    mExportStopSource = loglib::StopSource{};
    ReportExportProgress(0);
    mExport = std::move(details);
    mExportStartedAt = std::chrono::steady_clock::now();
    ++mExportGeneration;
    mExportInFlight = true;
    emit presentationChanged();
}

void LogSession::EndExport()
{
    mExport = {};
    if (!mExportInFlight)
    {
        return;
    }
    mExportInFlight = false;
    emit presentationChanged();
}

bool LogSession::CancelExport()
{
    const bool wasInFlight = mExportInFlight;
    // Ending first makes the finish handler ignore this worker.
    EndExport();
    mExportStopSource.RequestStop();
    DrainExportWatcher();
    return wasInFlight;
}

void LogSession::ReportExportProgress(qint64 rowsWritten) noexcept
{
    // Relaxed: the display only needs a recent value.
    mExportRowsWritten.storeRelaxed(rowsWritten);
}

int LogSession::FindFirstRowAtOrAfterTimestamp(int timeCol, std::int64_t targetMicros) const
{
    if (mModel == nullptr || mSortFilterProxyModel == nullptr || mRowOrderProxyModel == nullptr)
    {
        return -1;
    }
    const int sourceRowCount = mModel->rowCount();
    if (timeCol < 0 || sourceRowCount == 0)
    {
        return -1;
    }

    // Cell -> epoch micros. `nullopt` for rows whose timestamp
    // slot is missing / unpromoted; both searches below skip such
    // rows explicitly (treating them as `-inf` would break the
    // fast-path binary search's monotonicity invariant).
    const auto tsFor = [this, timeCol](int sourceRow) -> std::optional<std::int64_t> {
        return loglib::AsEpochMicroseconds(
            mModel->Table().ValueAt(static_cast<std::size_t>(sourceRow), static_cast<std::size_t>(timeCol))
        );
    };

    // Source row -> visible through the outer proxy? Respects the
    // mid-proxy's newest-first reversal and the active row filter.
    const auto isVisible = [this](int sourceRow) -> bool {
        const QModelIndex sourceIdx = mModel->index(sourceRow, 0);
        const QModelIndex midIdx = mRowOrderProxyModel->mapFromSource(sourceIdx);
        if (!midIdx.isValid())
        {
            return false;
        }
        return mSortFilterProxyModel->mapFromSource(midIdx).isValid();
    };

    // Outer proxy row -> source row, or `-1` when the mapping is
    // transiently broken (proxy layout change in flight).
    const auto proxyRowToSource = [this](int proxyRow) -> int {
        const QModelIndex proxyIdx = mSortFilterProxyModel->index(proxyRow, 0);
        const QModelIndex midIdx = mSortFilterProxyModel->mapToSource(proxyIdx);
        if (!midIdx.isValid())
        {
            return -1;
        }
        const QModelIndex sourceIdx = mRowOrderProxyModel->mapToSource(midIdx);
        return sourceIdx.isValid() ? sourceIdx.row() : -1;
    };

    const int userSortColumn = mSortFilterProxyModel->SortColumn();
    const bool timestampsMonotonic = mModel->TimestampsAreMonotonic();

    if (userSortColumn < 0 && timestampsMonotonic)
    {
        // Avoid an index array that would cost about 40 MiB for 10 million rows.
        //
        // Missing timestamps require an explicit skip -- there is
        // no `-inf` / `+inf` rule that preserves the monotonicity
        // `lower_bound` needs when gaps interleave valid rows. Each
        // probe walks forward from `mid` to the first valid ts.
        // Worst case (all rows missing) is O(N); typical case
        // (rare gaps) stays O(log N).
        //
        // Invariants:
        //   * `[0, lo)`  -- every row has "missing OR ts < target".
        //   * `[hi, sourceRowCount)` -- either empty or all-missing
        //     as observed by the `hi = mid` branch.
        // At `lo == hi`, the answer (if any) is the first valid
        // ts >= target in `[lo, sourceRowCount)`.
        int lo = 0;
        int hi = sourceRowCount;
        while (lo < hi)
        {
            const int mid = lo + ((hi - lo) / 2);
            int probe = mid;
            std::int64_t probeTsValue = 0;
            bool probeHasTs = false;
            for (; probe < hi; ++probe)
            {
                if (const auto probeTs = tsFor(probe); probeTs.has_value())
                {
                    probeTsValue = *probeTs;
                    probeHasTs = true;
                    break;
                }
            }
            if (!probeHasTs)
            {
                // `[mid, hi)` is all missing -- shrink to the left.
                hi = mid;
            }
            else if (probeTsValue < targetMicros)
            {
                lo = probe + 1;
            }
            else
            {
                hi = probe;
            }
        }

        if (lo >= sourceRowCount)
        {
            return -1;
        }

        // Happy path: `lo` itself is a valid, visible answer.
        // Skips the proxy walk below in the common no-filter case,
        // keeping the fast path O(log N) end-to-end.
        {
            const auto ts = tsFor(lo);
            if (ts.has_value() && *ts >= targetMicros && isVisible(lo))
            {
                return lo;
            }
        }

        // Otherwise walk the outer proxy (not the source) for the
        // smallest visible source row `>= lo` with a valid ts.
        // Scan visible rows so heavy filtering does not scale with all source rows.
        //
        // Correctness: the binary-search invariant guarantees
        // every source row `>= lo` is either missing or has
        // ts >= target, so any visible one with a valid ts
        // qualifies; the smallest such row is earliest
        // chronologically (by monotonicity).
        int best = -1;
        const int proxyRowCount = mSortFilterProxyModel->rowCount();
        for (int proxyRow = 0; proxyRow < proxyRowCount; ++proxyRow)
        {
            const int sourceRow = proxyRowToSource(proxyRow);
            if (sourceRow < lo)
            {
                continue;
            }
            const auto ts = tsFor(sourceRow);
            if (!ts.has_value() || *ts < targetMicros)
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

    if (userSortColumn < 0)
    {
        // Non-monotonic source: the binary search above would
        // silently return a wrong row. Walk the outer proxy and
        // pick the visible row with the smallest ts satisfying
        // `>= target` -- the chronologically earliest match.
        int best = -1;
        std::int64_t bestTs = std::numeric_limits<std::int64_t>::max();
        const int proxyRowCount = mSortFilterProxyModel->rowCount();
        for (int proxyRow = 0; proxyRow < proxyRowCount; ++proxyRow)
        {
            const int sourceRow = proxyRowToSource(proxyRow);
            if (sourceRow < 0)
            {
                continue;
            }
            const auto ts = tsFor(sourceRow);
            if (!ts.has_value() || *ts < targetMicros)
            {
                continue;
            }
            if (*ts < bestTs)
            {
                bestTs = *ts;
                best = sourceRow;
            }
        }
        return best;
    }

    // User sort active: linear scan in display order so "first"
    // matches the user's chosen sort (may not be earliest in
    // wall-clock time).
    const int proxyRowCount = mSortFilterProxyModel->rowCount();
    for (int proxyRow = 0; proxyRow < proxyRowCount; ++proxyRow)
    {
        const int sourceRow = proxyRowToSource(proxyRow);
        if (sourceRow < 0)
        {
            continue;
        }
        const auto ts = tsFor(sourceRow);
        if (ts.has_value() && *ts >= targetMicros)
        {
            return sourceRow;
        }
    }
    return -1;
}

int LogSession::FindColumnIndexByKeys(const std::vector<std::string> &keys) const
{
    if (mModel == nullptr || keys.empty())
    {
        return -1;
    }
    const auto &columns = mModel->Layout().Columns();
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].keys == keys)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}
