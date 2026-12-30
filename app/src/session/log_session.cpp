#include "session/log_session.hpp"

#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/input_files.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_exporter.hpp"
#include "session/session_history_manager.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/query/filter_compile.hpp>

#include <QAbstractItemModel>
#include <QFileInfo>
#include <QModelIndex>
#include <QScopeGuard>
#include <QString>
#include <QTimer>
#include <QUuid>
#include <Qt>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_set>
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

/** Whether any condition of an expression passes a test. */
// NOLINTNEXTLINE(misc-no-recursion): bounded by the depth of the expression.
template <class Test> [[nodiscard]] bool AnyCondition(const loglib::FilterExpression &expression, const Test &test)
{
    return std::visit(
        // NOLINTBEGIN(misc-no-recursion): bounded by the depth of the expression.
        [&test]<class N>(const N &node) -> bool {
            if constexpr (std::is_same_v<N, loglib::FilterExpression::Leaf>)
            {
                return test(node.condition);
            }
            else if constexpr (std::is_same_v<N, loglib::FilterExpression::Not>)
            {
                return node.child != nullptr && AnyCondition(*node.child, test);
            }
            else
            {
                return std::ranges::any_of(node.children, [&test](const loglib::FilterExpression &child) {
                    return AnyCondition(child, test);
                });
            }
        },
        // NOLINTEND(misc-no-recursion)
        expression.node
    );
}

/** Returns the parts that an expression combines with And. An expression of another kind is its only part. */
[[nodiscard]] std::vector<loglib::FilterExpression> TopLevelParts(loglib::FilterExpression expression)
{
    if (auto *root = std::get_if<loglib::FilterExpression::And>(&expression.node); root != nullptr)
    {
        return std::move(root->children);
    }
    std::vector<loglib::FilterExpression> parts;
    parts.push_back(std::move(expression));
    return parts;
}

/**
 * The parts of an expression that the Filters menu cannot list, which are the top-level parts that are neither a
 * condition nor a negated one. An edit of a listed filter has to keep them.
 */
[[nodiscard]] std::vector<loglib::FilterExpression> AdvancedParts(const loglib::FilterExpression &expression)
{
    std::vector<loglib::FilterExpression> parts = TopLevelParts(expression);
    std::erase_if(parts, [](const loglib::FilterExpression &part) {
        return logapp::ExpressionToFilter(part).has_value();
    });
    return parts;
}

/**
 * Wraps a part that looks like a filter but does not fit its column, so that AdvancedParts keeps it instead of taking
 * it for a filter of the menu.
 */
[[nodiscard]] loglib::FilterExpression AsAdvancedPart(loglib::FilterExpression part)
{
    std::vector<loglib::FilterExpression> wrapped;
    wrapped.push_back(std::move(part));
    return loglib::MakeAnd(std::move(wrapped));
}

} // namespace

SessionInstanceId SessionInstanceId::Next() noexcept
{
    // Zero stands for no session.
    static std::atomic<Value> counter{0};
    return SessionInstanceId{counter.fetch_add(1, std::memory_order_relaxed) + 1};
}

LogSession::LogSession(
    AppSettings &settings,
    ThemeControl *theme,
    SessionHistoryManager *historyManager,
    QObject *parent,
    const DiagnosticsLoggers &loggers,
    SessionInstanceId id
)
    : QObject(parent),
      mSettings(settings),
      mHistoryManager(historyManager),
      // The model needs the anchors and the highlights.
      mAnchors(new AnchorManager(this)),
      mHighlights(new HighlightRuleSet(this)),
      mModel(new LogModel(this, theme, mAnchors, mHighlights)),
      mRowOrderProxyModel(new RowOrderProxyModel(this)),
      mSortFilterProxyModel(new LogFilterModel(this)),
      mAnchorRemovals(new RemovedAnchors(mAnchors, mModel, this))
{
    mInstanceId = id.isValid() ? id : SessionInstanceId::Next();
    mAppLogger = loggers.app.with({loglib::field::SESSION, mInstanceId.value()});
    mLogger = loggers.loglib.with({loglib::field::SESSION, mInstanceId.value()});
    mModel->SetLogger(mAppLogger);
    mRowOrderProxyModel->setSourceModel(mModel);
    mSortFilterProxyModel->setSourceModel(mRowOrderProxyModel);
    mSortFilterProxyModel->SetLogModel(mModel);
    ConnectModel();
    // After ConnectModel, so that the session is up to date when they hear from the model.
    mExporter = new SessionExporter(*this);
    mLoader = new SessionLoader(*this);
    connect(mExporter, &SessionExporter::runningChanged, this, &LogSession::presentationChanged);
    connect(mLoader, &SessionLoader::stateChanged, this, &LogSession::presentationChanged);
    ConnectSettings();
    ConnectMergedLogs();
}

void LogSession::ConnectMergedLogs()
{
    connect(mAnchors, &AnchorManager::anchorChanged, this, [this] {
        if (!mAnchors->Entries().empty())
        {
            DismissMergedLogs();
        }
    });
    connect(mModel, &LogModel::columnEdited, this, &LogSession::DismissMergedLogs);
    connect(mModel, &QAbstractItemModel::columnsMoved, this, [this] {
        // While a log loads, the columns move on their own, and the user cannot move them.
        if (!IsSessionActive())
        {
            DismissMergedLogs();
        }
    });
}

void LogSession::SetMergedLogs(std::vector<QStringList> logs)
{
    mMergedLogs = std::move(logs);
    emit mergedLogsChanged();
}

void LogSession::DismissMergedLogs()
{
    if (!mMergedLogs.empty())
    {
        SetMergedLogs({});
    }
}

void LogSession::KeepOpenedMergedLogs()
{
    if (mMergedLogs.empty())
    {
        return;
    }
    std::unordered_set<std::string> opened;
    if (mCurrentSource.has_value())
    {
        for (const loglib::SourceLocator &locator : mCurrentSource->locators)
        {
            opened.insert(locator.key);
        }
    }
    std::vector<QStringList> logs = mMergedLogs;
    const auto removed = std::erase_if(logs, [&opened](const QStringList &files) {
        return std::ranges::none_of(files, [&opened](const QString &file) {
            return opened.contains(logapp::PathKeyOf(file));
        });
    });
    if (logs.size() < 2)
    {
        logs.clear();
    }
    if (removed > 0)
    {
        SetMergedLogs(std::move(logs));
    }
}

bool LogSession::HasViewToLose() const
{
    return !Filters().empty() || HasAdvancedConditions() || !mView.highlightRules.empty() ||
           HasDirtyHighlightEditorDraft() || !mAnchors->Entries().empty() || mSortFilterProxyModel->SortColumn() >= 0 ||
           !mCustomTabLabel.isEmpty() || mModel->columnCount() > 0;
}

void LogSession::ConnectSettings()
{
    mModel->SetShowLevelIcons(mSettings.ShowLevelIcons());
    connect(&mSettings, &AppSettings::showLevelIconsChanged, mModel, &LogModel::SetShowLevelIcons);
    ApplyDisplayOrder();
    connect(&mSettings, &AppSettings::streamNewestFirstChanged, this, &LogSession::ApplyDisplayOrder);
    connect(&mSettings, &AppSettings::fileNewestFirstChanged, this, &LogSession::ApplyDisplayOrder);
    connect(
        &mSettings, &AppSettings::autoDetectRotatedHistoryChanged, this, &LogSession::ApplyRotationHistoryPreference
    );
}

void LogSession::ApplyDisplayOrder()
{
    // A file that is loaded completely still follows the preference for files.
    const bool isFile = EffectiveTerminalMode() == Mode::Static;
    mRowOrderProxyModel->SetReversed(isFile ? mSettings.FileNewestFirst() : mSettings.StreamNewestFirst());
    emit displayOrderApplied();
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

    // Also the conditions inside an Or or a Not, which are not listed filters.
    const bool rebuild = AnyCondition(mView.expression, [&](const loglib::FilterCondition &condition) {
        return isAffected(condition) &&
               (reason != EnumColumnsChangeReason::Grew || !EnumFilterFullyResolved(*mModel, condition));
    });
    // The installed filter can also test the column by something else than selected values.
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
    AssignAutoSaveUuid({});

    // Their workers use the models.
    delete mLoader;
    mLoader = nullptr;
    delete mExporter;
    mExporter = nullptr;

    // Destroy dependents first so model back-pointers remain valid.
    delete mAnchorRemovals;
    mAnchorRemovals = nullptr;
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

bool LogSession::IsFileTail() const noexcept
{
    return mCurrentSource.has_value() && mCurrentSource->kind == loglib::SourceDescriptor::Kind::File &&
           mCurrentSource->follow;
}

bool LogSession::HasLiveEntryToUpdate() const
{
    // An entry that the user removed from the history must not come back only because its tab closes.
    return mHistoryManager != nullptr && (IsFileTail() || IsNetworkStream()) && !HasNoLog() &&
           mHistoryManager->Contains(mAutoSaveUuid);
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
    return loglib::CanReopen(mCurrentSource) ? SessionCloseDecision::Autosave : SessionCloseDecision::Prompt;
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
    if (IsFileTail())
    {
        return SessionSourceMode::LiveTailFile;
    }
    if (mLoader->IsOpeningFile())
    {
        return SessionSourceMode::Compressed;
    }
    return mCurrentSource->locators.size() > 1 ? SessionSourceMode::MultiFile : SessionSourceMode::File;
}

SessionPresentationSnapshot LogSession::PresentationSnapshot() const
{
    SessionPresentationSnapshot snapshot;

    std::uint32_t ops = 0;
    if (mLoader->IsOpeningFile())
    {
        ops |= static_cast<std::uint32_t>(SessionOperationState::Decompressing);
    }
    if (mExporter->IsRunning())
    {
        ops |= static_cast<std::uint32_t>(SessionOperationState::Exporting);
    }
    const bool isNetwork =
        mCurrentSource.has_value() && mCurrentSource->kind == loglib::SourceDescriptor::Kind::NetworkStream;
    const bool isStdin = mCurrentSource.has_value() && mCurrentSource->kind == loglib::SourceDescriptor::Kind::Stdin;
    if (mSourceWaiting)
    {
        // A network source only waits until the first bytes arrive, so nothing has connected yet.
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
        // A live tail that has no rows yet is ingesting, not parsing.
        ops |= static_cast<std::uint32_t>(SessionOperationState::Parsing);
    }
    if (mMode == Mode::LiveTail && !mSourceWaiting)
    {
        ops |= static_cast<std::uint32_t>(SessionOperationState::Ingesting);
    }
    if (const QtStreamingLogSink *sink = mModel->Sink(); sink != nullptr && sink->IsPaused())
    {
        ops |= static_cast<std::uint32_t>(SessionOperationState::Paused);
    }
    if (!mPendingPresentation.failureTitle.isEmpty() || mLoader->HasOpenErrors())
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

    // The tab has no room for the path. Files get the same name as in Recent Sessions.
    if (mCurrentSource.has_value() && !mCurrentSource->locators.empty() &&
        mCurrentSource->kind == loglib::SourceDescriptor::Kind::File)
    {
        loglib::LogConfiguration named;
        // The name of a followed file must not change with every rotated file that loads before it.
        named.source = mCurrentSource->follow ? SourceWithWaitingFiles() : *mCurrentSource;
        snapshot.shortLabel = SessionHistoryManager::BuildLabel(named);
        snapshot.tooltip = QString::fromStdString(MainLocatorOf(*named.source).path);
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
        // A path that ends in a separator has no file name.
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

    snapshot.rowCount = mModel->rowCount();
    snapshot.errorCount = mStreamingErrorCount;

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

bool LogSession::HasNoLog() const
{
    return mModel->rowCount() == 0 && mMode == Mode::Idle &&
           (!mCurrentSource.has_value() || mLastTerminalMode == Mode::Idle);
}

bool LogSession::IsNetworkStream() const noexcept
{
    return mCurrentSource.has_value() && mCurrentSource->kind == loglib::SourceDescriptor::Kind::NetworkStream;
}

bool LogSession::CanStartListening() const
{
    return IsNetworkStream() && mMode == Mode::Idle && mModel->rowCount() == 0;
}

void LogSession::SetListenError(QString error)
{
    if (mListenError == error)
    {
        return;
    }
    mListenError = std::move(error);
    emit presentationChanged();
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

void LogSession::ApplyConfiguration(loglib::LogConfiguration configuration, const QString &path, SortTime sortTime)
{
    // The old filter and sort refer to columns by position, so they have to go before the columns do.
    mSortFilterProxyModel->SetFilterExpression(loglib::CompiledFilterExpression{});
    mSortFilterProxyModel->sort(-1);
    emit sortRestored();

    SetView(std::move(configuration.view));
    mModel->ReplaceLayout(loglib::ColumnLayout(std::move(configuration.columns)));
    ReportErrors(
        tr("Configuration warnings: %1").arg(QFileInfo(path).fileName()),
        MessagesAsParseErrors(mModel->Table().TakeLayoutWarnings())
    );

    mSortWaits = true;
    if (sortTime == SortTime::Now)
    {
        ApplyWaitingSort();
    }

    mAnchorRemovals->Forget();
    if (const std::size_t clamped = mAnchors->Replace(mView.anchors); clamped > 0)
    {
        ShowStatus(
            tr("%n anchors from a newer schema had their color clamped to slot %1.", nullptr, static_cast<int>(clamped))
                .arg(static_cast<qulonglong>(loglib::ANCHOR_PALETTE_SIZE))
        );
    }
    const std::vector<FilterValidationFailure> dropped = RestoreFilters();
    RestoreHighlightRules();
    if (const std::size_t inactive = mHighlights->InactiveCount(); inactive > 0)
    {
        ShowStatus(tr("%n highlight rules inactive against the loaded columns.", nullptr, static_cast<int>(inactive)));
    }
    ClearHighlightEditorDraft();
    DismissMergedLogs();
    emit configurationApplied();
    if (!dropped.empty())
    {
        ShowFailure(tr("Filters Dropped on Load"), DescribeDroppedFilters(dropped));
    }
}

void LogSession::ApplyWaitingSort()
{
    if (!std::exchange(mSortWaits, false) || mSortFilterProxyModel->SortColumn() >= 0)
    {
        return;
    }
    const std::optional<std::size_t> column =
        loglib::FindColumnByKeys(mView.sort.columnKeys, mModel->Layout().Columns());
    if (!column.has_value())
    {
        return;
    }
    mSortFilterProxyModel->sort(
        static_cast<int>(*column),
        mView.sort.direction == loglib::SortDirection::Descending ? Qt::DescendingOrder : Qt::AscendingOrder
    );
    emit sortRestored();
}

void LogSession::Clear()
{
    mLoader->ResetForNewSource();
    mSortFilterProxyModel->sort(-1);
    emit sortRestored();
    SetView({});
    mModel->ReplaceLayout(loglib::ColumnLayout{});
    RestoreHighlightRules();
    SetCustomTabLabel({});
    emit cleared();
}

void LogSession::ForgetSource()
{
    DetachAutoSaveUuid();
    mSortWaits = false;
    ResetFilters();
    ResetCurrentSource();
    SetFallbackTabLabel({});
    ForgetRows();
}

void LogSession::ForgetRows()
{
    DismissMergedLogs();
    mAnchorRemovals->Forget();
    mAnchors->ClearAll();
    ResetParseErrorLog();
    SetListenError({});
    ClearOpenFailures();
    ResetMode();
    ResetStreamingCountersAndFileName();
    // The compiled filters refer to values of the rows that are gone.
    CompileExpression();
}

void LogSession::AppendFilter(SessionFilter filter, bool enabled)
{
    std::string id = QUuid::createUuid().toString().toStdString();
    if (!enabled)
    {
        mDisabledFilters.insert(id);
    }
    mFilterOrder.push_back(id);
    mFilters.insert_or_assign(std::move(id), std::move(filter));
}

void LogSession::EraseFilter(const std::string &id)
{
    mFilters.erase(id);
    std::erase(mFilterOrder, id);
    mDisabledFilters.erase(id);
}

void LogSession::SetFilter(const std::string &id, SessionFilter filter)
{
    EraseFilter(id);
    mFilterOrder.push_back(id);
    mFilters.insert_or_assign(id, std::move(filter));
    InstallExpression(AdvancedParts(mView.expression));
    MarkFiltersDirty();
}

void LogSession::RemoveFilter(const std::string &id)
{
    EraseFilter(id);
    InstallExpression(AdvancedParts(mView.expression));
    MarkFiltersDirty();
}

void LogSession::SetFilterEnabled(const std::string &id, bool enabled)
{
    if (!mFilters.contains(id) || enabled == IsFilterEnabled(id))
    {
        return;
    }
    if (enabled)
    {
        mDisabledFilters.erase(id);
    }
    else
    {
        mDisabledFilters.insert(id);
    }
    InstallExpression(AdvancedParts(mView.expression));
    MarkFiltersDirty();
}

bool LogSession::HasAdvancedConditions() const
{
    return !AdvancedParts(mView.expression).empty();
}

void LogSession::RemoveAdvancedConditions()
{
    InstallExpression({});
    MarkFiltersDirty();
}

void LogSession::ClearFilters()
{
    mFilters.clear();
    mFilterOrder.clear();
    mDisabledFilters.clear();
    InstallExpression({});
    MarkFiltersDirty();
}

void LogSession::ResetFilters()
{
    mFilters.clear();
    mFilterOrder.clear();
    mDisabledFilters.clear();
    InstallExpression({});
    ClearFiltersDirty();
}

void LogSession::SetFilterExpression(loglib::FilterExpression expression)
{
    // The editor did not show the ones that are switched off, so the user did not remove them.
    std::erase_if(mFilters, [this](const auto &filter) { return IsFilterEnabled(filter.first); });
    std::erase_if(mFilterOrder, [this](const std::string &id) { return IsFilterEnabled(id); });

    const auto &columns = mModel->Layout().Columns();
    std::vector<loglib::FilterExpression> advanced;
    for (loglib::FilterExpression &part : TopLevelParts(std::move(expression)))
    {
        std::optional<SessionFilter> filter = logapp::ExpressionToFilter(part);
        if (!filter.has_value())
        {
            advanced.push_back(std::move(part));
            continue;
        }
        // The query language accepts conditions that the filter editor cannot show, such as a text test on an
        // enumeration column.
        if (ValidateFilterAgainstColumns(filter->condition, mModel->Table()).has_value())
        {
            advanced.push_back(AsAdvancedPart(std::move(part)));
            continue;
        }
        // The query names one key of the column. Take all of them, so that the filter still finds the column after one
        // of its keys is removed.
        if (const auto column = loglib::FindColumnByKeys(filter->condition.columnKeys, columns); column.has_value())
        {
            filter->condition.columnKeys = columns[*column].keys;
        }
        AppendFilter(std::move(*filter));
    }
    InstallExpression(std::move(advanced));
    MarkFiltersDirty();
}

std::vector<FilterValidationFailure> LogSession::RestoreFilters()
{
    mFilters.clear();
    mFilterOrder.clear();
    mDisabledFilters.clear();

    std::vector<FilterValidationFailure> dropped;
    std::vector<loglib::FilterExpression> advanced;
    const auto restore = [&](SessionFilter filter, bool enabled) {
        if (auto failure = ValidateFilterAgainstColumns(filter.condition, mModel->Table()); failure.has_value())
        {
            dropped.push_back(std::move(*failure));
            return;
        }
        AppendFilter(std::move(filter), enabled);
    };
    for (loglib::FilterExpression &part : TopLevelParts(mView.expression))
    {
        std::optional<SessionFilter> filter = logapp::ExpressionToFilter(part);
        if (!filter.has_value())
        {
            advanced.push_back(std::move(part));
        }
        // Dropping a condition that hides rows would show them again, so it stays for the advanced editor.
        else if (filter->hidesMatches && ValidateFilterAgainstColumns(filter->condition, mModel->Table()).has_value())
        {
            advanced.push_back(AsAdvancedPart(std::move(part)));
        }
        else
        {
            restore(std::move(*filter), true);
        }
    }
    // InstallExpression writes this list again, so go through a copy.
    for (const loglib::FilterExpression &part : std::vector(mView.disabledFilters))
    {
        if (std::optional<SessionFilter> filter = logapp::ExpressionToFilter(part); filter.has_value())
        {
            restore(std::move(*filter), false);
        }
    }
    InstallExpression(std::move(advanced));
    ClearFiltersDirty();
    return dropped;
}

void LogSession::InstallExpression(std::vector<loglib::FilterExpression> advanced)
{
    loglib::FilterExpression::And root;
    root.children.reserve(mFilterOrder.size() + advanced.size());
    mView.disabledFilters.clear();
    for (const std::string &id : mFilterOrder)
    {
        if (!IsFilterEnabled(id))
        {
            mView.disabledFilters.push_back(logapp::FilterToExpression(mFilters.at(id)));
            continue;
        }
        root.children.push_back(logapp::FilterToExpression(mFilters.at(id)));
    }
    std::ranges::move(advanced, std::back_inserter(root.children));
    mView.expression.node = std::move(root);
    CompileExpression();
    if (!Filters().empty() || HasAdvancedConditions())
    {
        DismissMergedLogs();
    }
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
    if (!mView.highlightRules.empty())
    {
        DismissMergedLogs();
    }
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
    if (sortColumn >= 0 || !mSortWaits)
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
        return mModel->Anchors().IsStream(entry.pathKey);
    });
}

loglib::LogConfiguration LogSession::BuildConfiguration()
{
    UpdateView();
    loglib::LogConfiguration configuration;
    configuration.columns = mModel->Layout().Columns();
    configuration.view = mView;
    if (!mCurrentSource.has_value() || !loglib::HasLocators(mCurrentSource))
    {
        return configuration;
    }
    configuration.source = SourceWithWaitingFiles();
    return configuration;
}

loglib::SourceDescriptor LogSession::SourceWithWaitingFiles() const
{
    // The callers have checked that there is a source.
    loglib::SourceDescriptor source = mCurrentSource.value_or(loglib::SourceDescriptor());
    if (source.kind == loglib::SourceDescriptor::Kind::File)
    {
        const QStringList waiting = mLoader->WaitingFiles();
        for (const QString &file : waiting)
        {
            if (!loglib::ContainsPathKey(source, logapp::PathKeyOf(file)))
            {
                loglib::AppendLocator(source, logapp::CanonicalDisplayPath(file).toStdString());
            }
        }
    }
    return source;
}

bool LogSession::SavesColumnsOnly() const noexcept
{
    return mCurrentSource.has_value() && mCurrentSource->kind == loglib::SourceDescriptor::Kind::Stdin;
}

void LogSession::SaveToFile(const QString &path, loglib::SaveScope scope)
{
    loglib::SaveConfiguration(BuildConfiguration(), logapp::QStringToFsPath(path), scope);
    if (scope == loglib::SaveScope::Full)
    {
        ClearFiltersDirty();
    }
}

bool LogSession::SaveSnapshot(bool publishOpenWindow)
{
    if (!CanPersistRestorableSnapshot())
    {
        return true;
    }
    bool published = false;
    const QString uuid =
        mHistoryManager->WriteSnapshotAndPublish(BuildConfiguration(), mAutoSaveUuid, publishOpenWindow, &published);
    if (uuid.isEmpty())
    {
        return false;
    }
    AssignAutoSaveUuid(uuid);
    mAutoSaveUuidPublished = mAutoSaveUuidPublished || published;
    return true;
}

void LogSession::ContinueAutoSave(const QString &uuid)
{
    const bool isLive = IsFileTail() || IsNetworkStream();
    if (isLive && uuid != mAutoSaveUuid && mHistoryManager != nullptr && mHistoryManager->IsHeld(uuid))
    {
        return;
    }
    AssignAutoSaveUuid(uuid);
    mAutoSaveUuidPublished = mHistoryManager != nullptr && mHistoryManager->Touch(uuid) &&
                             !RestorableSessionUuid().isEmpty() && mHistoryManager->AddOpenSession(uuid);
}

void LogSession::SetMode(Mode mode)
{
    if (mMode == mode)
    {
        return;
    }
    if (mode == Mode::Idle && mMode != Mode::Idle)
    {
        mLastTerminalMode = mMode;
    }
    mMode = mode;
    if (mode != Mode::Idle)
    {
        ApplyDisplayOrder();
    }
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

void LogSession::SetStreamingLineCount(qsizetype count) noexcept
{
    // The snapshot asks the model for its rows, so there is nothing to announce.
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

void LogSession::SetFirstStreamingBatchSeen(bool seen)
{
    if (mFirstStreamingBatchSeen == seen)
    {
        return;
    }
    mFirstStreamingBatchSeen = seen;
    emit presentationChanged();
}

void LogSession::SetSourceWaiting(bool waiting)
{
    if (mSourceWaiting == waiting)
    {
        return;
    }
    mSourceWaiting = waiting;
    emit presentationChanged();
}

void LogSession::TriggerRotationFlash()
{
    const bool wasActive = mRotationFlashActive;
    mRotationFlashActive = true;
    if (!wasActive)
    {
        emit rotationFlashChanged(true);
    }
    const std::uint64_t generation = ++mRotationFlashGeneration;
    QTimer::singleShot(ROTATION_FLASH_DURATION_MS, this, [this, generation] {
        // A later rotation has its own timer.
        if (mRotationFlashGeneration != generation)
        {
            return;
        }
        mRotationFlashActive = false;
        emit rotationFlashChanged(false);
    });
}

void LogSession::SetStreamingFileName(QString fileName)
{
    if (mStreamingFileName == fileName)
    {
        return;
    }
    mStreamingFileName = std::move(fileName);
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
    if (!mCustomTabLabel.isEmpty())
    {
        DismissMergedLogs();
    }
    emit presentationChanged();
}

void LogSession::ResetStreamingCountersAndFileName()
{
    // Announce all changes at once.
    const bool changed = !mStreamingFileName.isEmpty() || mStreamingLineCount != 0 || mStreamingErrorCount != 0 ||
                         mFirstStreamingBatchSeen || mSourceWaiting;
    mStreamingFileName.clear();
    mStreamingLineCount = 0;
    mStreamingErrorCount = 0;
    mFirstStreamingBatchSeen = false;
    mSourceWaiting = false;
    if (changed)
    {
        emit presentationChanged();
    }
}

void LogSession::ResetStreamingProgress()
{
    // Announce all changes at once.
    const bool changed =
        mStreamingLineCount != 0 || mStreamingErrorCount != 0 || mFirstStreamingBatchSeen || !mFollowsNewest;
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
    // Sources cannot be compared, so every new one counts as a change.
    const bool hadValue = mCurrentSource.has_value();
    mCurrentSource = std::move(source);
    const bool hasValue = mCurrentSource.has_value();
    if (hadValue || hasValue)
    {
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

void LogSession::SetFollowsFile(bool follows)
{
    if (mCurrentSource.has_value() && mCurrentSource->kind == loglib::SourceDescriptor::Kind::File)
    {
        mCurrentSource->follow = follows;
    }
}

void LogSession::ApplyRotationHistoryPreference(bool enabled)
{
    mDisableRotationHistoryOverride = false;
    if (mCurrentSource.has_value())
    {
        mCurrentSource->followRotationSiblings = enabled;
    }
    emit presentationChanged();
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

std::optional<std::uint64_t> LogSession::HoldRows()
{
    if (!IsLiveTailSession() || !mModel->IsStreamingActive())
    {
        return std::nullopt;
    }
    const std::uint64_t hold = mModel->Sink()->Hold();
    emit presentationChanged();
    return hold;
}

void LogSession::ReleaseRows(std::uint64_t hold)
{
    QtStreamingLogSink *const sink = mModel->Sink();
    if (!sink->IsHeldBy(hold))
    {
        return;
    }
    sink->Release(hold);
    if (!sink->IsHeld())
    {
        emit rowsReleased();
        emit presentationChanged();
    }
}

bool LogSession::AreRowsHeld() const
{
    const QtStreamingLogSink *const sink = mModel->Sink();
    return sink != nullptr && sink->IsHeld();
}

void LogSession::StopStreaming()
{
    if (mModel == nullptr || !mModel->IsStreamingActive())
    {
        return;
    }
    mExporter->Cancel();
    mModel->StopAndKeepRows();
    // The model can report the end before the paused rows are flushed, so the pause is over only now.
    emit presentationChanged();
}

void LogSession::ReportErrors(
    const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source
)
{
    if (!errors.empty())
    {
        emit errorsReported(title, errors, source);
    }
}

void LogSession::AddOpenFailures(std::vector<OpenFailure> failures)
{
    if (failures.empty())
    {
        return;
    }
    std::ranges::move(failures, std::back_inserter(mOpenFailures));
    emit openFailuresChanged();
    // The loader marks the session as failed until it has handed the failures over.
    emit presentationChanged();
}

void LogSession::ClearOpenFailures()
{
    if (mOpenFailures.empty())
    {
        return;
    }
    mOpenFailures.clear();
    emit openFailuresChanged();
}

void LogSession::ReportFailedTail(const QString &path, const std::exception &error)
{
    mAppLogger.warn(error, {loglib::field::INPUT, path.toStdString()}, "opening the tail failed");
    AddOpenFailures({OpenFailure::OfFile(OpenFailure::Kind::FollowedFile, path, QString::fromUtf8(error.what()))});
}

void LogSession::ReportFailedListener(const QString &address, const QString &reason)
{
    const std::string message = "Failed to listen on " + address.toStdString() + ": " + reason.toStdString();
    mAppLogger.warn(std::runtime_error(message), "opening the stream failed");
    SetListenError(reason);
}

void LogSession::ShowStatus(const QString &message)
{
    emit statusMessage(message);
}

void LogSession::ShowFailure(const QString &title, const QString &message)
{
    emit failed(title, message);
}

void LogSession::ResetParseErrorLog() noexcept
{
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

void LogSession::SetLastFindQuery(FindQuery query) noexcept
{
    mFindQuery = std::move(query);
}

const LogSession::FindMatchCache &LogSession::SetFindMatchCache(FindMatchCache cache) noexcept
{
    return mFindMatchCache.emplace(std::move(cache));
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

void LogSession::SetDisableRotationHistoryOverride(bool disable)
{
    mDisableRotationHistoryOverride = disable;
    emit presentationChanged();
}

void LogSession::SetAutoSaveUuid(const QString &uuid)
{
    AssignAutoSaveUuid(uuid);
}

void LogSession::AssignAutoSaveUuid(const QString &uuid)
{
    if (mHistoryManager != nullptr)
    {
        mHistoryManager->Hold(uuid);
        mHistoryManager->Release(mAutoSaveUuid);
    }
    mAutoSaveUuid = uuid;
}

void LogSession::SetAutoSaveUuidPublished(bool published) noexcept
{
    mAutoSaveUuidPublished = published;
}

void LogSession::DetachAutoSaveUuid()
{
    if (mAutoSaveUuid.isEmpty())
    {
        return;
    }
    // Removing the id takes a lock that all running programs share, so skip it if the id was never published.
    if (mAutoSaveUuidPublished && mHistoryManager != nullptr)
    {
        mHistoryManager->RemoveOpenSession(mAutoSaveUuid);
    }
    AssignAutoSaveUuid({});
    mAutoSaveUuidPublished = false;
}

bool LogSession::CanPersistRestorableSnapshot() const noexcept
{
    if (mHistoryManager == nullptr)
    {
        return false;
    }
    return mCurrentSource.has_value() ? loglib::CanReopen(mCurrentSource) : !mAutoSaveUuid.isEmpty();
}

bool LogSession::ShouldAutoDetectRotationHistory() const
{
    if (mDisableRotationHistoryOverride)
    {
        return false;
    }
    return mSettings.AutoDetectRotatedHistory();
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
    // A saved configuration without a source brings back its columns.
    return !mCurrentSource.has_value() || loglib::CanReopen(mCurrentSource) ? mAutoSaveUuid : QString();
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

    // Rows without a timestamp are skipped. Treating them as very old or very new would break the binary search.
    const auto tsFor = [this, timeCol](int sourceRow) -> std::optional<std::int64_t> {
        return loglib::AsEpochMicroseconds(
            mModel->Table().ValueAt(static_cast<std::size_t>(sourceRow), static_cast<std::size_t>(timeCol))
        );
    };

    const auto isVisible = [this](int sourceRow) -> bool {
        const QModelIndex sourceIdx = mModel->index(sourceRow, 0);
        const QModelIndex midIdx = mRowOrderProxyModel->mapFromSource(sourceIdx);
        if (!midIdx.isValid())
        {
            return false;
        }
        return mSortFilterProxyModel->mapFromSource(midIdx).isValid();
    };

    // Gives -1 while the proxies are being rearranged.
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
        // Search the rows directly, because an index of them would cost about 40 MiB for 10 million rows.
        //
        // A row without a timestamp says nothing about the order, so each step walks forward to the next row that has
        // one. Before lo, every row is too early or has no timestamp. From hi on, every row is late enough or has no
        // timestamp.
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
                // No row from mid to hi has a timestamp.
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

        // Without a filter this row is usually visible, so the walk below is not needed.
        {
            const auto ts = tsFor(lo);
            if (ts.has_value() && *ts >= targetMicros && isVisible(lo))
            {
                return lo;
            }
        }

        // Every later row with a timestamp is late enough, so take the first visible one. Walk the visible rows,
        // because a strict filter leaves only a few of them.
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
        // The times are not in order, so look at every visible row for the earliest one that is late enough.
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

    // With a user sort, the first row on the screen counts, even if it is not the earliest one.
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

std::size_t LogSession::NetworkDroppedBytes() const
{
    const bool isNetwork =
        mCurrentSource.has_value() && mCurrentSource->kind == loglib::SourceDescriptor::Kind::NetworkStream;
    return isNetwork ? mModel->DroppedByteCount() : 0;
}

QString LogSession::NetworkDropExplanation()
{
    return tr("The network stream was read more slowly than the sender wrote, so the oldest bytes were dropped.");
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
