#include "session/log_session.hpp"

#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/parse_error_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/find_matches.hpp"
#include "session/input_files.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_description.hpp"
#include "session/session_exporter.hpp"
#include "session/session_filters.hpp"
#include "session/session_loader.hpp"
#include "session/source_label.hpp"
#include "settings/app_settings.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/core/log_value.hpp>

#include <QAbstractItemModel>
#include <QFileInfo>
#include <QModelIndex>
#include <QString>
#include <QTimer>
#include <QUuid>
#include <Qt>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

SessionInstanceId SessionInstanceId::Next() noexcept
{
    // Zero stands for no session.
    static std::atomic<Value> counter{0};
    return SessionInstanceId{counter.fetch_add(1, std::memory_order_relaxed) + 1};
}

LogSession::LogSession(const SessionServices &services, QObject *parent, SessionInstanceId id)
    : QObject(parent),
      mSettings(services.settings),
      mTheme(services.theme),
      mTemplates(services.templates),
      mStore(services.store),
      // The model needs the anchors and the highlights.
      mAnchors(new AnchorManager(this)),
      mHighlights(new HighlightRuleSet(this)),
      mModel(new LogModel(services.theme, this, mAnchors, mHighlights)),
      mRowOrderProxyModel(new RowOrderProxyModel(this)),
      mSortFilterProxyModel(new LogFilterModel(this)),
      mAnchorRemovals(new RemovedAnchors(mAnchors, mModel, this)),
      mParseErrors(new ParseErrorModel(this))
{
    mInstanceId = id.isValid() ? id : SessionInstanceId::Next();
    mAppLogger = services.loggers.app.with({loglib::field::SESSION, mInstanceId.value()});
    mLogger = services.loggers.loglib.with({loglib::field::SESSION, mInstanceId.value()});
    mModel->SetLogger(mAppLogger);
    mModel->SetTimeZone(services.timeZone);
    mRowOrderProxyModel->setSourceModel(mModel);
    mSortFilterProxyModel->setSourceModel(mRowOrderProxyModel);
    mSortFilterProxyModel->SetLogModel(mModel);
    mFindMatches = new FindMatches(*mSortFilterProxyModel, this);
    mFilters = new SessionFilters(*mModel, *mSortFilterProxyModel, mView, this);
    // Connected first, so that the session is up to date when others hear about new filters.
    connect(mFilters, &SessionFilters::changed, this, &LogSession::OnFiltersChanged);
    ConnectModel();
    // After ConnectModel, so that the session is up to date when they hear from the model.
    mExporter = new SessionExporter(*this);
    mLoader = new SessionLoader(*this);
    connect(&mLoader->Source(), &SessionSource::changed, this, &LogSession::OnSourceChanged);
    connect(mExporter, &SessionExporter::runningChanged, this, &LogSession::presentationChanged);
    connect(mLoader, &SessionLoader::stateChanged, this, &LogSession::presentationChanged);
    ConnectSettings();
    mHighlightTimer.setSingleShot(true);
    connect(&mHighlightTimer, &QTimer::timeout, this, &LogSession::ApplyHighlightRules);
}

bool LogSession::HasViewToLose() const
{
    return mFilters->HasAny() || !mView.highlightRules.empty() || !mAnchors->Entries().empty() ||
           mSortFilterProxyModel->SortColumn() >= 0 || !mCustomTabLabel.isEmpty() || mModel->columnCount() > 0;
}

void LogSession::ConnectSettings()
{
    mModel->SetShowLevelIcons(mSettings.ShowLevelIcons());
    connect(&mSettings, &AppSettings::showLevelIconsChanged, mModel, &LogModel::SetShowLevelIcons);
    ApplyDisplayOrder();
    connect(&mSettings, &AppSettings::streamNewestFirstChanged, this, &LogSession::ApplyDisplayOrder);
    connect(&mSettings, &AppSettings::fileNewestFirstChanged, this, &LogSession::ApplyDisplayOrder);
}

const SessionSource &LogSession::Source() const noexcept
{
    return mLoader->Source();
}

bool LogSession::HoldsFiles() const
{
    // Before the first file is parsed, nothing describes the source, but only files are opened that way.
    const SessionSource &source = Source();
    // While the rotated files of a followed file load, they are already the start of a stream.
    return mLoader->FileToFollow().isEmpty() && !source.IsStream() &&
           (source.Descriptor().has_value() || source.State() == SourceState::Loading);
}

void LogSession::ApplyDisplayOrder()
{
    // A file that is loaded completely still follows the preference for files.
    mRowOrderProxyModel->SetReversed(HoldsFiles() ? mSettings.FileNewestFirst() : mSettings.StreamNewestFirst());
    emit displayOrderApplied();
}

void LogSession::OnSourceChanged(bool savedPart)
{
    const SessionSource &source = Source();
    const std::pair order{source.State(), HoldsFiles()};
    // Only when rows start to arrive or are of another kind, because the table scrolls then.
    if (source.IsActive() && order != mOrderedFor)
    {
        ApplyDisplayOrder();
    }
    mOrderedFor = order;
    emit presentationChanged();
    if (savedPart)
    {
        MarkUnsaved();
    }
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
    connect(mModel, &LogModel::lineCountChanged, this, &LogSession::OnLineCountChanged);
    connect(mModel, &LogModel::errorCountChanged, this, &LogSession::SetStreamingErrorCount);

    const auto changed = [this] { MarkUnsaved(); };
    connect(mAnchors, &AnchorManager::anchorChanged, this, changed);
    connect(mAnchors, &AnchorManager::anchorNoteChanged, this, changed);
    connect(mAnchors, &AnchorManager::anchorsReset, this, changed);
    connect(mSortFilterProxyModel, &LogFilterModel::sortChanged, this, changed);
    connect(mModel, &LogModel::columnEdited, this, changed);
    connect(mModel, &QAbstractItemModel::columnsMoved, this, changed);
}

void LogSession::OnLineCountChanged(qsizetype count)
{
    // The description asks the model for its rows, so there is nothing to announce.
    mStreamingLineCount = count;
    if (Source().IsLive() && !mLiveRowsArrived && count > 0)
    {
        mLiveRowsArrived = true;
        emit firstLiveRowsArrived();
    }
}

LogSession::~LogSession()
{
    // Their workers use the models.
    delete mLoader;
    mLoader = nullptr;
    delete mExporter;
    mExporter = nullptr;

    // Destroy dependents first so model back-pointers remain valid.
    delete mFilters;
    mFilters = nullptr;
    delete mFindMatches;
    mFindMatches = nullptr;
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

SessionCloseDecision LogSession::CloseDecision() const noexcept
{
    if (!HasUnsavedChanges())
    {
        return SessionCloseDecision::Silent;
    }
    return CanBeSaved() && mStore.IsAvailable() ? SessionCloseDecision::Autosave : SessionCloseDecision::Prompt;
}

bool LogSession::IsBlank() const
{
    // A loaded configuration names a source without opening it.
    if (const SessionSource &source = Source(); source.Descriptor().has_value() && !source.HasNoLog())
    {
        return false;
    }
    return ActivityOf(*this) == SessionActivity::Idle && mModel->rowCount() == 0 && mStreamingErrorCount == 0;
}

bool LogSession::CanStartListening() const
{
    return Source().IsNetworkStream() && !Source().IsActive() && mModel->rowCount() == 0;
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
        path.isEmpty() ? tr("Saved session warnings")
                       : tr("Configuration warnings: %1").arg(QFileInfo(path).fileName()),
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
    const std::vector<FilterValidationFailure> dropped = mFilters->Restore();
    RestoreHighlightRules();
    if (const std::size_t inactive = mHighlights->InactiveCount(); inactive > 0)
    {
        ShowStatus(tr("%n highlight rules inactive against the loaded columns.", nullptr, static_cast<int>(inactive)));
    }
    mLoader->DismissMergedLogs();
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
    ForgetSavedSession();
    mSortWaits = false;
    mFilters->Reset();
    SetFallbackTabLabel({});
}

void LogSession::ForgetRows()
{
    mAnchorRemovals->Forget();
    mAnchors->ClearAll();
    mParseErrors->Reset();
    ResetStreamingCounters();
    // The compiled filters refer to values of the rows that are gone.
    mFilters->Recompile();
}

void LogSession::ResetStreamingCounters()
{
    // Announce all changes at once.
    const bool changed = mStreamingLineCount != 0 || mStreamingErrorCount != 0 || mLiveRowsArrived;
    mStreamingLineCount = 0;
    mStreamingErrorCount = 0;
    mLiveRowsArrived = false;
    emit streamingProgressReset();
    if (changed)
    {
        emit presentationChanged();
    }
}

void LogSession::OnFiltersChanged(bool byUser)
{
    if (mFilters->HasAny())
    {
        mLoader->DismissMergedLogs();
    }
    MarkUnsaved();
    if (byUser)
    {
        MarkFiltersDirty();
    }
    else
    {
        ClearFiltersDirty();
    }
}

void LogSession::SetHighlightRules(std::vector<loglib::HighlightRule> rules)
{
    mView.highlightRules = std::move(rules);
    if (!mView.highlightRules.empty())
    {
        mLoader->DismissMergedLogs();
    }
    mHighlightTimer.start(std::max(HIGHLIGHT_PAUSE, 3 * mHighlightDuration));
    MarkFiltersDirty();
    MarkUnsaved();
}

void LogSession::ApplyPendingHighlightRules()
{
    if (mHighlightTimer.isActive())
    {
        ApplyHighlightRules();
    }
}

void LogSession::ApplyHighlightRules()
{
    mHighlightTimer.stop();
    QElapsedTimer duration;
    duration.start();
    mHighlights->SetRules(mView.highlightRules, mModel->Layout().Columns(), &mModel->Table());
    mHighlightDuration = std::chrono::milliseconds{duration.elapsed()};
}

void LogSession::RestoreHighlightRules()
{
    ApplyHighlightRules();
    MarkUnsaved();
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
    if (!loglib::HasLocators(Source().Descriptor()))
    {
        return configuration;
    }
    configuration.source = mLoader->SourceWithWaitingFiles();
    return configuration;
}

bool LogSession::SavesColumnsOnly() const noexcept
{
    const std::optional<loglib::SourceDescriptor> &source = Source().Descriptor();
    return source.has_value() && source->kind == loglib::SourceDescriptor::Kind::Stdin;
}

void LogSession::SaveToFile(const QString &path, loglib::SaveScope scope)
{
    loglib::SaveConfiguration(BuildConfiguration(), logapp::QStringToFsPath(path), scope);
    if (scope == loglib::SaveScope::Full)
    {
        ClearFiltersDirty();
    }
}

bool LogSession::SaveSnapshot(SessionStore::Listing listing)
{
    if (!CanBeSaved())
    {
        mHasChangesToSave = false;
        mIsListingDue = false;
        return true;
    }
    // Another program can have removed the saved session. Then it is written again, restored or not.
    if (mIsRestoring && !mSaved.IsEmpty() && mStore.Has(mSaved.Id()))
    {
        return true;
    }
    if (!mStore.Save(BuildConfiguration(), mSaved, listing))
    {
        MarkUnsaved(listing);
        return false;
    }
    mHasChangesToSave = false;
    if (listing == SessionStore::Listing::MoveToTop)
    {
        mIsListingDue = false;
    }
    return true;
}

bool LogSession::SaveChanges(SessionStore::Listing listing)
{
    if (mIsListingDue)
    {
        listing = SessionStore::Listing::MoveToTop;
    }
    if (listing == SessionStore::Listing::Unchanged && !mHasChangesToSave && !mSaved.IsEmpty() &&
        mStore.Has(mSaved.Id()))
    {
        return true;
    }
    return SaveSnapshot(listing);
}

void LogSession::MarkUnsaved(SessionStore::Listing listing)
{
    mHasChangesToSave = true;
    mIsListingDue = mIsListingDue || listing == SessionStore::Listing::MoveToTop;
    emit savedStateChanged();
}

bool LogSession::CanBeSaved() const noexcept
{
    return loglib::CanReopen(Source().Descriptor());
}

void LogSession::SetSavedSession(SavedSession saved)
{
    mSaved = std::move(saved);
}

void LogSession::ForgetSavedSession()
{
    mSaved = {};
    mIsListingDue = false;
    MarkUnsaved();
}

void LogSession::AwaitRestore()
{
    if (!mIsRestoring)
    {
        return;
    }
    // Queued, because these signals also come between two steps of the loader.
    const auto type = static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection);
    connect(mLoader, &SessionLoader::stateChanged, this, &LogSession::CheckRestore, type);
    connect(this, &LogSession::presentationChanged, this, &LogSession::CheckRestore, type);
    QMetaObject::invokeMethod(this, &LogSession::CheckRestore, Qt::QueuedConnection);
}

void LogSession::CheckRestore()
{
    if (!mLoader->IsOpeningFile() && mLoader->FileToFollow().isEmpty() && Source().State() != SourceState::Loading)
    {
        EndRestore();
    }
}

void LogSession::EndRestore()
{
    if (!std::exchange(mIsRestoring, false))
    {
        return;
    }
    emit restoreSettled();
    if (mHasChangesToSave)
    {
        emit savedStateChanged();
    }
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
        mLoader->DismissMergedLogs();
    }
    emit presentationChanged();
    emit savedStateChanged();
}

void LogSession::SetPaused(bool paused)
{
    if (!mModel->IsStreamingActive())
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
    if (!Source().IsLive() || !mModel->IsStreamingActive())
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
    if (!mModel->IsStreamingActive())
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
        mParseErrors->Append(title, errors, source);
        emit errorsReported(title, errors, source);
    }
}

void LogSession::ShowStatus(const QString &message)
{
    emit statusMessage(message);
}

void LogSession::ShowFailure(const QString &title, const QString &message)
{
    emit failed(title, message);
}

std::size_t LogSession::NetworkDroppedBytes() const
{
    return Source().IsNetworkStream() ? mModel->DroppedByteCount() : 0;
}

QString LogSession::NetworkDropExplanation()
{
    return tr("The network stream was read more slowly than the sender wrote, so the oldest bytes were dropped.");
}

int LogSession::FindColumnIndexByKeys(const std::vector<std::string> &keys) const
{
    if (keys.empty())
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
