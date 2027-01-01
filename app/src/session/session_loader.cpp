#include "session/session_loader.hpp"

#include "models/anchor_manager.hpp"
#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "session/column_merge.hpp"
#include "session/input_files.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/source_label.hpp"
#include "settings/app_settings.hpp"
#include "settings/regex_template_registry.hpp"
#include "support/qstring_path.hpp"
#include "support/readable_amount.hpp"
#include "support/uuid_utils.hpp"

#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/core/error.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/decompressed_file.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/regex_template_catalog.hpp>

#include <QFileInfo>
#include <QFuture>
#include <QScopeGuard>
#include <QtConcurrent/QtConcurrent>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>

namespace
{

/** Returns the file that was loaded last, or null when no file is loaded. */
[[nodiscard]] const loglib::FileLineSource *LastLoadedFile(const LogModel &model)
{
    for (const auto &source : std::views::reverse(model.Data().Sources()))
    {
        if (const auto *file = dynamic_cast<const loglib::FileLineSource *>(source.get()); file != nullptr)
        {
            return file;
        }
    }
    return nullptr;
}

/** Appends the files that the list does not have yet. */
void AppendNewFiles(QStringList &list, const QStringList &files)
{
    for (const QString &file : files)
    {
        const std::string key = logapp::PathKeyOf(file);
        if (std::ranges::none_of(list, [&key](const QString &known) { return logapp::PathKeyOf(known) == key; }))
        {
            list.append(file);
        }
    }
}

} // namespace

SessionLoader::SessionLoader(LogSession &session)
    : QObject(&session), mSession(session), mModel(*session.Model()), mSource(new SessionSource(this))
{
    connect(&mWatcher, &QFutureWatcherBase::finished, this, &SessionLoader::OnFileOpened);
    connect(&mModel, &LogModel::streamingFinished, this, &SessionLoader::OnParsed);
    connect(&mSession.Settings(), &AppSettings::retentionLinesChanged, this, &SessionLoader::ApplyRetention);
    connect(&mSession, &LogSession::rowsReleased, this, &SessionLoader::ApplyRetention);
    // The source of a stream with auto-detection is saved with the format that was found.
    connect(&mModel, &LogModel::streamFormatDetected, mSource, &SessionSource::SetFormat);
    // It stays set until the source is back, so the status keeps saying that it is unavailable.
    connect(&mModel, &LogModel::sourceStatusChanged, this, [this](loglib::SourceStatus status) {
        mSource->SetWaiting(status == loglib::SourceStatus::Waiting);
    });
    ConnectMergedLogs();
    connect(
        &mSession.Settings(),
        &AppSettings::autoDetectRotatedHistoryChanged,
        this,
        &SessionLoader::ApplyRotationHistoryPreference
    );
}

void SessionLoader::ApplyRetention()
{
    const std::size_t rows = mSession.Settings().RetentionLines();
    // A file that is still loading would lose its first rows, and an export reads the rows that a lower limit removes.
    // The limit applies when the export has ended.
    if (rows != mModel.RetentionCap() && mSource->State() != SourceState::Loading && !mSession.AreRowsHeld())
    {
        mModel.SetRetentionCap(rows);
    }
}

SessionLoader::~SessionLoader()
{
    mStopSource.RequestStop();
    mWatcher.waitForFinished();
}

const loglib::RegexTemplateCatalog &SessionLoader::Templates() const noexcept
{
    return mSession.Templates().Catalog();
}

bool SessionLoader::RemembersRotatedFiles() const
{
    return !mRotationOff && mSession.Settings().AutoDetectRotatedHistory();
}

bool SessionLoader::FollowsRotatedFiles() const
{
    if (!mSession.Settings().AutoDetectRotatedHistory())
    {
        return false;
    }
    const std::optional<loglib::SourceDescriptor> &source = mSource->Descriptor();
    return !source.has_value() || source->followRotationSiblings;
}

loglib::SourceDescriptor SessionLoader::FileSource(loglib::FormatSpec format, std::string path, std::string key) const
{
    const std::optional<loglib::SourceDescriptor> &old = mSource->Descriptor();
    // A saved session already names all of its files. One that cannot be opened now must stay in it.
    const bool isNamed = old.has_value() && old->kind == loglib::SourceDescriptor::Kind::File && !old->follow &&
                         loglib::ContainsPathKey(*old, key);
    loglib::SourceDescriptor source{
        .kind = loglib::SourceDescriptor::Kind::File,
        .format = std::move(format),
        .locators = {{.path = std::move(path), .key = std::move(key)}},
    };
    source.followRotationSiblings = RemembersRotatedFiles();
    if (isNamed)
    {
        source.locators = old->locators;
        source.followRotationSiblings = source.followRotationSiblings && old->followRotationSiblings;
    }
    return source;
}

loglib::SourceDescriptor SessionLoader::SourceWithWaitingFiles() const
{
    loglib::SourceDescriptor source = mSource->Descriptor().value_or(loglib::SourceDescriptor());
    if (mSource->Descriptor().has_value() && source.kind == loglib::SourceDescriptor::Kind::File)
    {
        const QStringList waiting = WaitingFiles();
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

void SessionLoader::ForgetRows()
{
    DismissMergedLogs();
    mListenError.clear();
    ClearOpenFailures();
    mSource->Unload();
    mSession.ForgetRows();
}

void SessionLoader::AddOpenFailures(std::vector<OpenFailure> failures)
{
    if (failures.empty())
    {
        return;
    }
    std::ranges::move(failures, std::back_inserter(mOpenFailures));
    emit openFailuresChanged();
}

void SessionLoader::ClearOpenFailures()
{
    if (mOpenFailures.empty())
    {
        return;
    }
    mOpenFailures.clear();
    emit openFailuresChanged();
}

void SessionLoader::ReportFailedTail(const QString &path, const std::exception &error)
{
    mSession.AppLogger().warn(error, {loglib::field::INPUT, path.toStdString()}, "opening the tail failed");
    AddOpenFailures({OpenFailure::OfFile(OpenFailure::Kind::FollowedFile, path, QString::fromUtf8(error.what()))});
}

void SessionLoader::ReportFailedListener(const QString &address, const QString &reason)
{
    const std::string message = "Failed to listen on " + address.toStdString() + ": " + reason.toStdString();
    mSession.AppLogger().warn(std::runtime_error(message), "opening the stream failed");
    mListenError = reason;
    emit stateChanged();
}

void SessionLoader::ConnectMergedLogs()
{
    const AnchorManager *const anchors = mSession.Anchors();
    connect(anchors, &AnchorManager::anchorChanged, this, [this, anchors] {
        if (!anchors->Entries().empty())
        {
            DismissMergedLogs();
        }
    });
    connect(&mModel, &LogModel::columnEdited, this, &SessionLoader::DismissMergedLogs);
    connect(&mModel, &QAbstractItemModel::columnsMoved, this, [this] {
        // While a log loads, the columns move on their own, and the user cannot move them.
        if (!mSource->IsActive())
        {
            DismissMergedLogs();
        }
    });
}

void SessionLoader::SetMergedLogs(std::vector<QStringList> logs)
{
    mMergedLogs = std::move(logs);
    emit mergedLogsChanged();
}

void SessionLoader::DismissMergedLogs()
{
    if (!mMergedLogs.empty())
    {
        SetMergedLogs({});
    }
}

void SessionLoader::KeepOpenedMergedLogs()
{
    if (mMergedLogs.empty())
    {
        return;
    }
    std::unordered_set<std::string> opened;
    if (const std::optional<loglib::SourceDescriptor> &source = mSource->Descriptor(); source.has_value())
    {
        for (const loglib::SourceLocator &locator : source->locators)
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

loglib::ParserOptions SessionLoader::MakeParserOptions() const
{
    loglib::ParserOptions options;
    options.logger = mSession.Logger();
    options.columns = mModel.Layout().Columns();
    // Timestamps without an offset were written in the zone that the program shows. The model uses the same one.
    options.sourceTime.zone = mModel.TimeZone();
    return options;
}

void SessionLoader::ApplyRotationHistoryPreference(bool enabled)
{
    mRotationOff = false;
    mSource->SetFollowsRotatedFiles(enabled);
}

void SessionLoader::ResetForNewSource()
{
    RemoveRows();
    mSession.ForgetSource();
    mSource->Forget();
    ForgetRows();
    emit stateChanged();
    emit sourceReset();
}

void SessionLoader::RemoveRows()
{
    // The workers use the rows, so they have to stop first.
    mSession.Exporter()->Cancel();
    CancelOpening();
    mWaitingFiles.clear();
    mAddsToRows = false;
    mPendingFailures.clear();
    mReportedErrors = 0;
    mBundleWithView.clear();
    mFileToFollow.clear();
    mFilesBeforeRotation.clear();
    mRotationOff = false;
    {
        mResetting = true;
        const auto guard = qScopeGuard([this] { mResetting = false; });
        mModel.Reset();
    }
}

void SessionLoader::OpenFiles(const QStringList &files, RotatedHistory history)
{
    ClearOpenFailures();
    if (files.size() == 1 && IsSessionBundlePath(files.front()) && mModel.rowCount() == 0 &&
        !mSource->Descriptor().has_value())
    {
        mBundleWithView = files.front();
    }
    Enqueue(files, history);
}

void SessionLoader::Enqueue(const QStringList &files, RotatedHistory history)
{
    // The new rows would change the table while the export reads it.
    mSession.Exporter()->Cancel();

    mRotationOff = mRotationOff || history == RotatedHistory::Off;
    const bool isBusy = IsOpeningFile() || mModel.IsStreamingActive();
    const auto &source = mSource->Descriptor();
    RotatedFiles expanded{.files = files, .addedCount = 0, .primary = {}};
    if (history == RotatedHistory::Add && FollowsRotatedFiles())
    {
        // A source without rows only comes from a configuration, and none of its files is open.
        std::vector<std::string> openKeys;
        if (source.has_value() && (isBusy || mModel.rowCount() > 0))
        {
            std::ranges::transform(source->locators, std::back_inserter(openKeys), &loglib::SourceLocator::key);
        }
        expanded = AddRotatedFiles(files, openKeys);
    }

    if (expanded.addedCount > 0 || !mFilesBeforeRotation.isEmpty())
    {
        QStringList wanted = mFilesBeforeRotation.isEmpty() ? OpenAndWaitingFiles() : mFilesBeforeRotation;
        AppendNewFiles(wanted, files);
        RememberRotatedFiles(std::move(wanted), /*wasLiveTail=*/false);
    }

    mWaitingFiles.append(expanded.files);
    if (!isBusy && !mWaitingFiles.isEmpty())
    {
        if (mModel.rowCount() > 0)
        {
            mAddsToRows = true;
            if (mFileToFollow.isEmpty())
            {
                // The new files come after the one that was followed.
                mSource->EndFollowing();
            }
        }
        OpenOnWorker(mWaitingFiles.takeFirst());
    }

    if (expanded.addedCount > 0)
    {
        mSession.ShowStatus(tr("Loaded %n rotated companions alongside %1. Undo with File \u25b8 Undo Rotated History.",
                               nullptr,
                               expanded.addedCount)
                                .arg(QFileInfo(expanded.primary).fileName()));
    }
}

void SessionLoader::ReplaceWithFiles(const QStringList &files, RotatedHistory history)
{
    // The source of the session can turn the rotated files off, so ask before it is gone.
    const bool addRotated = history == RotatedHistory::Add && FollowsRotatedFiles();
    ResetForNewSource();
    if (history == RotatedHistory::Add && !addRotated)
    {
        history = RotatedHistory::Leave;
    }
    OpenFiles(files, history);
}

void SessionLoader::ReplaceWithFiles(
    loglib::LogConfiguration configuration, const QString &path, const QStringList &files, RotatedHistory history
)
{
    StartWithConfiguration(std::move(configuration), path, /*rowsFollow=*/!files.isEmpty());
    // Not OpenFiles, because a session bundle must not replace the configuration that was opened with it.
    Enqueue(files, history);
}

void SessionLoader::OpenSession(
    loglib::LogConfiguration configuration,
    const QString &path,
    SavedSession saved,
    Listening listening,
    RotatedHistory history
)
{
    const loglib::SourceDescriptor *source = FileSourceOf(configuration.source);
    const QStringList files = source != nullptr ? FilesOf(*source) : QStringList{};
    const bool isFollowed = source != nullptr && source->follow;
    // A stream has no end after which the rows could be sorted.
    StartWithConfiguration(
        std::move(configuration), path, /*rowsFollow=*/!files.isEmpty() && !isFollowed, std::move(saved)
    );
    if (isFollowed)
    {
        ContinueLiveTail(history);
    }
    else if (!files.isEmpty())
    {
        // The session names the rotated files that it had.
        Enqueue(files, history == RotatedHistory::Off ? RotatedHistory::Off : RotatedHistory::Leave);
    }
    else if (mSource->IsNetworkStream() && listening == Listening::Start)
    {
        const auto &named = mSource->Descriptor();
        const bool asksFirst = named.has_value() && named->listener.has_value() && named->listener->askBeforeStart;
        if (!asksFirst)
        {
            StartListening();
        }
    }
}

void SessionLoader::StartWithConfiguration(
    loglib::LogConfiguration configuration, const QString &path, bool rowsFollow, SavedSession saved
)
{
    ResetForNewSource();
    // Before the configuration is applied, which can show a dialog, so that the session is not saved twice meanwhile.
    mSession.SetSavedSession(std::move(saved));
    mSource->Describe(std::exchange(configuration.source, std::nullopt));
    mSession.ApplyConfiguration(
        std::move(configuration), path, rowsFollow ? LogSession::SortTime::AfterLoading : LogSession::SortTime::Now
    );
}

void SessionLoader::ApplyConfiguration(loglib::LogConfiguration configuration, const QString &path)
{
    // The export reads the columns that are replaced now.
    mSession.Exporter()->Cancel();
    // The saved session belongs to the view that is replaced now.
    mSession.ForgetSavedSession();
    mFilesBeforeRotation.clear();
    emit stateChanged();
    // The rows stay, so the source they came from stays with them, and so do their columns.
    if (mModel.rowCount() == 0)
    {
        mSource->Describe(std::exchange(configuration.source, std::nullopt));
    }
    else
    {
        configuration.columns =
            MergeColumns(std::move(configuration.columns), mModel.Layout().Columns(), mModel.Table().Data().Keys());
    }
    mSession.ApplyConfiguration(std::move(configuration), path, LogSession::SortTime::Now);
}

void SessionLoader::OpenLiveTail(const QString &file, RotatedHistory history)
{
    // The source of the session can turn the rotated files off, so ask before it is gone.
    const bool addRotated = history == RotatedHistory::Add && FollowsRotatedFiles();
    LeaveCurrentSource(QFileInfo(file).fileName());
    (void)FollowFile(
        file, addRotated, history == RotatedHistory::Add && mSession.Settings().AutoDetectRotatedHistory()
    );
}

void SessionLoader::ContinueLiveTail(RotatedHistory history)
{
    const loglib::SourceDescriptor *source = FileSourceOf(mSource->Descriptor());
    if (source == nullptr)
    {
        return;
    }
    // The oldest file comes first, so the last one is the file that was followed.
    const QString file = FilesOf(*source).constLast();
    const bool addRotated = history == RotatedHistory::Add && source->followRotationSiblings &&
                            mSession.Settings().AutoDetectRotatedHistory();
    // Without this check, the newest rotated file would be followed in place of a missing one.
    if (!QFileInfo::exists(file))
    {
        ReportFailedTail(file, std::runtime_error("the file does not exist"));
        return;
    }
    (void)FollowFile(file, addRotated, addRotated);
}

bool SessionLoader::FollowFile(const QString &file, bool addRotated, bool rememberRotated)
{
    RotatedFiles expanded{.files = {logapp::CanonicalDisplayPath(file)}, .addedCount = 0, .primary = {}};
    if (addRotated)
    {
        expanded = AddRotatedFiles({file}, {});
    }
    // The oldest file comes first, so the last one is still written to.
    const QString current = expanded.files.takeLast();
    if (expanded.files.isEmpty())
    {
        LiveStream stream;
        try
        {
            stream = OpenFileTail(current, mSession.Settings().RetentionLines(), Templates(), mSession.Logger());
        }
        catch (const std::exception &e)
        {
            ReportFailedTail(current, e);
            return false;
        }
        stream.source.followRotationSiblings = rememberRotated;
        if (const loglib::SourceDescriptor *saved = FileSourceOf(mSource->Descriptor());
            saved != nullptr && QFileInfo(current).size() == 0)
        {
            // The file is empty right after it was rotated, so its format cannot be detected.
            stream.source.format = saved->format;
        }
        mSource->Describe(stream.source);
        StartLiveStream(std::move(stream));
        return true;
    }

    if (std::optional<loglib::SourceDescriptor> source = mSource->Descriptor(); source.has_value())
    {
        // A saved session names its files from the start, so that it can be saved again while they load.
        source->locators.clear();
        source->follow = true;
        for (const QString &name : expanded.files + QStringList{current})
        {
            source->locators.push_back({.path = name.toStdString(), .key = logapp::PathKeyOf(name)});
        }
        mSource->Describe(std::move(source));
    }
    mWaitingFiles = expanded.files;
    mFileToFollow = current;
    RememberRotatedFiles({file}, /*wasLiveTail=*/true);
    OpenOnWorker(mWaitingFiles.takeFirst());
    mSession.ShowStatus(
        expanded.addedCount > 0
            ? tr("Loaded %n rotated companions alongside %1. Undo with File \u25b8 Undo Rotated History.",
                 nullptr,
                 expanded.addedCount)
                  .arg(QFileInfo(file).fileName())
            : tr("Live-tailing %1; loaded its older segments as history. Undo with File \u25b8 Undo Rotated History.")
                  .arg(QFileInfo(current).fileName())
    );
    return true;
}

void SessionLoader::OpenLiveStream(LiveStream stream)
{
    LeaveCurrentSource(stream.name);
    mSource->Describe(stream.source);
    StartLiveStream(std::move(stream));
}

void SessionLoader::LeaveCurrentSource(const QString &next)
{
    if (!mWaitingFiles.isEmpty())
    {
        mSession.ShowStatus(
            tr("Discarded %n queued files before opening '%1'.", nullptr, static_cast<int>(mWaitingFiles.size()))
                .arg(next)
        );
    }
    // A tab whose first file is still only being opened has no log yet either.
    const bool isOpeningFirst = IsOpeningFile() && !mAddsToRows && mModel.rowCount() == 0;
    if (mSource->HasNoLog() || isOpeningFirst)
    {
        RemoveRows();
        // The saved session belongs to the source that was named so far.
        mSession.ForgetSavedSession();
        mSource->Forget();
        mSession.SetFallbackTabLabel({});
        ForgetRows();
        // A stream has no end after which the rows could be sorted.
        mSession.ApplyWaitingSort();
        emit stateChanged();
        emit sourceReset();
        return;
    }
    if (mFileToFollow.isEmpty())
    {
        // Files that were never opened do not belong to the session that is saved now.
        CancelOpening();
        mWaitingFiles.clear();
    }
    (void)mSession.SaveSnapshot(SessionStore::Listing::MoveToTop);
    ResetForNewSource();
}

bool SessionLoader::Listen(const NetworkStreamConfig &config)
{
    if (!mSource->HasNoLog())
    {
        // The entry of the old address gets the columns and the filters that it had last.
        (void)mSession.SaveSnapshot(SessionStore::Listing::MoveToTop);
    }
    // This waits until the old listener has closed its port.
    RemoveRows();
    ForgetRows();
    loglib::SourceDescriptor source = DescribeListener(config);
    std::optional<loglib::SourceDescriptor> old = mSource->Descriptor();
    if (old.has_value() && old->listener.has_value())
    {
        // The user agrees now, and only the addresses matter here.
        old->listener->askBeforeStart = false;
    }
    if (logapp::LiveKeyOf(source) != logapp::LiveKeyOf(old))
    {
        // Each address has a saved session of its own.
        mSession.ForgetSavedSession();
        mSession.SetFallbackTabLabel({});
    }
    mSource->Describe(source);
    emit stateChanged();
    emit sourceReset();

    LiveStream stream;
    try
    {
        stream = OpenNetworkListener(config, std::nullopt, mSession.Logger());
    }
    catch (const std::exception &e)
    {
        ReportFailedListener(
            QString::fromStdString(source.locators.front().path), OpenFailure::ListenReason(e, config.port)
        );
        return false;
    }
    mSource->Describe(stream.source);
    StartLiveStream(std::move(stream));
    return true;
}

bool SessionLoader::StartListening()
{
    if (!mSource->IsNetworkStream())
    {
        return false;
    }
    const loglib::SourceDescriptor source = mSource->Descriptor().value_or(loglib::SourceDescriptor());
    const std::optional<NetworkStreamConfig> config = ListenerConfigOf(source);
    if (!config.has_value())
    {
        const QString address = source.locators.empty() ? QString() : QString::fromStdString(source.locators[0].path);
        ReportFailedListener(address, tr("the address is not valid"));
        return false;
    }
    return Listen(*config);
}

QStringList SessionLoader::OpenAndWaitingFiles() const
{
    QStringList files;
    // A source without rows only comes from a configuration, and none of its files is open.
    const bool isOpen = IsOpeningFile() || mModel.IsStreamingActive() || mModel.rowCount() > 0;
    if (const loglib::SourceDescriptor *source = FileSourceOf(mSource->Descriptor()); isOpen && source != nullptr)
    {
        AppendNewFiles(files, FilesOf(*source));
    }
    AppendNewFiles(files, WaitingFiles());
    return files;
}

void SessionLoader::RememberRotatedFiles(QStringList original, bool wasLiveTail)
{
    mFilesBeforeRotation = std::move(original);
    mWasLiveTailBeforeRotation = wasLiveTail;
    emit stateChanged();
}

void SessionLoader::UndoRotatedFiles()
{
    // Resetting the session clears the list.
    const QStringList files = mFilesBeforeRotation;
    if (files.isEmpty())
    {
        return;
    }
    if (mWasLiveTailBeforeRotation)
    {
        OpenLiveTail(files.front(), RotatedHistory::Leave);
    }
    else
    {
        ReplaceWithFiles(files, RotatedHistory::Leave);
    }
}

void SessionLoader::RequestStop() noexcept
{
    mStopSource.RequestStop();
}

QStringList SessionLoader::WaitingFiles() const
{
    QStringList files;
    if (IsOpeningFile())
    {
        files.append(mOpeningPath);
    }
    files.append(mWaitingFiles);
    if (!mFileToFollow.isEmpty())
    {
        files.append(mFileToFollow);
    }
    return files;
}

void SessionLoader::OpenOnWorker(const QString &path)
{
    const std::filesystem::path file = logapp::QStringToFsPath(path);
    // The size lets the window show a percentage before the worker reports anything.
    std::error_code error;
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange): a flag cast in <filesystem> of MSVC
    const std::uintmax_t size = std::filesystem::file_size(file, error);

    mStopSource = loglib::StopSource{};
    mBytesRead.storeRelaxed(0);
    mBytesTotal.storeRelaxed(error ? 0 : static_cast<qint64>(size));
    mOpeningStartedAt = std::chrono::steady_clock::now();
    mOpeningPath = path;
    mSource->StartOpening();
    emit stateChanged();

    loglib::DecompressedFile::Options options;
    options.stopToken = mStopSource.GetToken();
    options.logger = mSession.Logger();
    // The worker may use this object, because the destructor waits for it.
    options.progress = [this](const loglib::DecompressedFile::Progress &progress) {
        mBytesRead.storeRelaxed(static_cast<qint64>(progress.bytesIn));
        mBytesTotal.storeRelaxed(static_cast<qint64>(progress.totalBytesIn));
    };
    // NOLINTNEXTLINE(bugprone-exception-escape): QtConcurrent stores an exception in the future
    mWatcher.setFuture(QtConcurrent::run([file, options = std::move(options)] { return OpenFile(file, options); }));
}

SessionLoader::OpenResult SessionLoader::OpenFile(
    const std::filesystem::path &path, const loglib::DecompressedFile::Options &options
)
{
    OpenResult result;
    const std::string name = "'" + logapp::FsPathToQString(path).toStdString() + "'";
    try
    {
        result.file = std::make_shared<loglib::OpenedFile>(loglib::OpenFileSource(path, options));
        if (result.file->source == nullptr)
        {
            result.error = "Failed to open " + name;
        }
    }
    catch (const loglib::OperationCancelled &)
    {
        result.cancelled = true;
    }
    catch (const loglib::FormatError &e)
    {
        // The message about a damaged bundle does not say that it is one.
        result.error = loglib::HasSessionBundleExtension(path)
                           ? std::string("it is not a valid session bundle: ") + e.what()
                           : std::string(e.what());
    }
    catch (const std::exception &e)
    {
        result.error = e.what();
    }
    catch (...)
    {
        result.error = "Failed to open " + name;
    }
    return result;
}

void SessionLoader::CancelOpening()
{
    if (!IsOpeningFile())
    {
        return;
    }
    // Forgetting the path first makes OnFileOpened ignore this worker.
    mOpeningPath.clear();
    mStopSource.RequestStop();
    mWatcher.waitForFinished();
    mWatcher.setFuture(QFuture<OpenResult>{});
    emit stateChanged();
}

void SessionLoader::OnFileOpened()
{
    // Cancelling gives the watcher an empty future, which also reports that it finished.
    if (!IsOpeningFile())
    {
        return;
    }
    const QString path = std::exchange(mOpeningPath, {});
    OpenResult result = mWatcher.result();
    // The file must not stay open longer than its rows.
    mWatcher.setFuture(QFuture<OpenResult>{});
    emit stateChanged();

    const bool bringsView = path == mBundleWithView;
    if (bringsView)
    {
        mBundleWithView.clear();
    }

    // The worker can be done just before the user cancels. The cancel wins.
    if (result.cancelled || mStopSource.StopRequested())
    {
        mSession.AppLogger().info({loglib::field::INPUT, path.toStdString()}, "opening the file cancelled");
        mSession.ShowStatus(tr("Opening cancelled: %1").arg(QFileInfo(path).fileName()));
        ContinueAfterFailedFile();
        return;
    }

    std::optional<OpenFailure> failure;
    if (!result.error.empty())
    {
        failure = OpenFailure::OfFile(OpenFailure::Kind::File, path, QString::fromStdString(result.error));
    }
    // Refuse unknown content here, before a parser reports every line.
    else if (!CanOpenFileFormat(result.file->effectivePath, Templates()))
    {
        failure = OpenFailure::OfUnknownFormat(path);
    }
    if (failure.has_value())
    {
        mSession.AppLogger().warn(
            std::runtime_error(failure->Text().toStdString()),
            {loglib::field::INPUT, path.toStdString()},
            "opening the file failed"
        );
        mPendingFailures.push_back(std::move(*failure));
        ContinueAfterFailedFile();
        return;
    }

    loglib::OpenedFile &opened = *result.file;
    if (bringsView && opened.bundle.has_value() && !mSource->Descriptor().has_value())
    {
        loglib::LogConfiguration configuration = std::move(opened.bundle->configuration);
        // The anchors belong to the rows of this file, wherever it was written.
        const std::string key = logapp::PathKeyOf(path);
        for (loglib::AnchorEntry &anchor : configuration.view.anchors)
        {
            anchor.pathKey = key;
        }
        mSession.ApplyConfiguration(std::move(configuration), path, LogSession::SortTime::AfterLoading);
    }
    if (opened.codec != loglib::DecompressedFile::Codec::None)
    {
        const std::string_view codec = loglib::CodecName(opened.codec);
        mSession.ShowStatus(tr("Decompressed %1 (%2 \u2192 %3, %4) in %5")
                                .arg(
                                    QFileInfo(path).fileName(),
                                    logapp::ReadableBytes(static_cast<std::int64_t>(opened.compressedSize)),
                                    logapp::ReadableBytes(static_cast<std::int64_t>(opened.decompressedSize)),
                                    QString::fromLatin1(codec.data(), static_cast<qsizetype>(codec.size())),
                                    logapp::ReadableDuration(std::chrono::steady_clock::now() - mOpeningStartedAt)
                                ));
    }
    ParseFile(path, std::move(opened));
}

void SessionLoader::ContinueAfterFailedFile()
{
    if (!mWaitingFiles.isEmpty())
    {
        OpenOnWorker(mWaitingFiles.takeFirst());
    }
    else if (!mFileToFollow.isEmpty())
    {
        FollowWaitingFileLater();
    }
    else if (mAddsToRows)
    {
        // Earlier files did load.
        Finish(StreamingResult::Success);
    }
    else
    {
        ReportOpenErrors();
        mSource->Abandon();
        KeepOpenedMergedLogs();
    }
}

void SessionLoader::ParseFile(const QString &path, loglib::OpenedFile opened)
{
    // The path of the file that the user knows, so that a saved session unpacks a compressed file again.
    std::string displayPath = logapp::CanonicalDisplayPath(path).toStdString();
    std::string key = logapp::PathKeyOf(path);
    // Every file has its own format. The session keeps the one of the first file.
    const loglib::FormatSpec format = DetectFileFormat(opened.effectivePath, Templates());

    const bool isFirst = !mAddsToRows;
    mAddsToRows = true;
    const QString name = QFileInfo(path).fileName();
    if (isFirst)
    {
        // The model forgets the errors of an earlier file without rows when it begins again.
        mReportedErrors = 0;
        if (mFileToFollow.isEmpty() && (mSource->IsFileTail() || mSource->IsNetworkStream()))
        {
            // The file replaces a live source that could not be opened. The saved session belongs to that one.
            mSession.ForgetSavedSession();
        }
        loglib::SourceDescriptor source = FileSource(format, std::move(displayPath), std::move(key));
        source.follow = !mFileToFollow.isEmpty();
        mSource->StartFile(std::move(source), name);
        mSession.ResetStreamingCounters();
        emit loadingStarted();
    }
    else
    {
        mSource->ContinueWithFile(displayPath, key, name);
    }

    auto parse = [sink = mModel.Sink(), file = opened.source.get(), options = MakeParserOptions(), format](
                     const loglib::StopToken &stopToken
                 ) mutable {
        options.stopToken = stopToken;
        loglib::ParseFile(*file, format, *sink, options);
    };
    // The source keeps an unpacked temporary copy for as long as its rows exist.
    if (isFirst)
    {
        mModel.BeginStreaming(std::move(opened.source), std::move(parse));
    }
    else
    {
        mModel.AppendStreaming(std::move(opened.source), std::move(parse));
    }
}

void SessionLoader::OnParsed(StreamingResult result)
{
    if (mResetting)
    {
        return;
    }
    mSource->SetWaiting(false);
    if (result == StreamingResult::Success)
    {
        ReportParsedFile();
        if (!mWaitingFiles.isEmpty())
        {
            OpenOnWorker(mWaitingFiles.takeFirst());
            return;
        }
    }
    mWaitingFiles.clear();
    if (!mFileToFollow.isEmpty())
    {
        FollowWaitingFileLater();
        return;
    }
    Finish(result);
}

void SessionLoader::ReportParsedFile()
{
    const std::vector<loglib::ParseError> &all = mModel.StreamingErrors();
    const std::size_t first = std::min(mReportedErrors, all.size());
    mReportedErrors = all.size();

    const bool isFile = mSource->State() == SourceState::Loading;
    const loglib::FileLineSource *file = LastLoadedFile(mModel);
    if (first < all.size())
    {
        const QString &name = mSource->Name();
        // Line numbers restart in every file, so they need the file they belong to.
        mSession.ReportErrors(
            name.isEmpty() ? tr("Error Parsing Logs") : tr("Error Parsing Logs \u2014 %1").arg(name),
            {std::next(all.begin(), static_cast<std::ptrdiff_t>(first)), all.end()},
            isFile && file != nullptr ? logapp::FsPathToQString(file->Path()) : QString{}
        );
        return;
    }
    const std::span<const loglib::LogLine> lines = mModel.Data().Lines();
    if (isFile && (lines.empty() || lines.back().Source() != file))
    {
        // Without this, opening such a file looks as if nothing happened.
        mSession.ShowStatus(tr("\"%1\" has no log lines.").arg(mSource->Name()));
    }
}

void SessionLoader::ReportOpenErrors()
{
    AddOpenFailures(std::exchange(mPendingFailures, {}));
}

void SessionLoader::FollowWaitingFileLater()
{
    // The model reports the end of a file while it still stops it. A stream started now would be stopped too.
    QMetaObject::invokeMethod(this, &SessionLoader::FollowWaitingFile, Qt::QueuedConnection);
}

void SessionLoader::FollowWaitingFile()
{
    // Another file may have been opened in the meantime. The end of that one leads here again.
    if (mFileToFollow.isEmpty() || IsOpeningFile() || mModel.IsStreamingActive())
    {
        return;
    }
    const QString path = std::exchange(mFileToFollow, {});
    const std::size_t retention = mSession.Settings().RetentionLines();
    LiveStream stream;
    try
    {
        stream = OpenFileTail(path, retention, Templates(), mSession.Logger());
    }
    catch (const std::exception &e)
    {
        ReportFailedTail(path, e);
        // The files that were loaded before it stay, and opening the session again tries to follow the file.
        mSource->AddFile(logapp::CanonicalDisplayPath(path).toStdString(), logapp::PathKeyOf(path));
        ContinueAfterFailedFile();
        return;
    }
    ReportOpenErrors();

    const loglib::SourceLocator &locator = stream.source.locators.front();
    if (const loglib::SourceDescriptor *files = FileSourceOf(mSource->Descriptor()); files != nullptr)
    {
        // The rotated files stay part of the source, so that all of them are saved.
        // They also decide the format, because a file is empty right after it was rotated.
        stream.source.format = files->format;
        mSource->AddFile(locator.path, locator.key);
    }
    else
    {
        loglib::SourceDescriptor source = FileSource(stream.source.format, locator.path, locator.key);
        source.follow = true;
        mSource->Describe(std::move(source));
    }

    const auto rows = static_cast<std::size_t>(mModel.rowCount());
    if (rows > retention)
    {
        mSession.ShowStatus(
            tr("Historical prefix (%n lines) exceeds the stream retention cap (%L1); older prefix rows may be "
               "trimmed as the tail advances.",
               nullptr,
               static_cast<int>(rows))
                .arg(static_cast<qulonglong>(retention))
        );
    }
    StartLiveStream(std::move(stream));
}

void SessionLoader::StartLiveStream(LiveStream stream)
{
    const std::size_t retention = mSession.Settings().RetentionLines();
    const bool addsToRows = mModel.rowCount() > 0;
    mSource->StartStream(stream.name);
    if (!addsToRows)
    {
        // The model begins again, without the errors of rotated files that had no rows.
        mReportedErrors = 0;
        mSession.ResetStreamingCounters();
    }
    emit loadingStarted();

    auto lines = std::make_unique<loglib::StreamLineSource>(stream.identity);
    std::optional<loglib::FormatSpec> format;
    loglib::StreamDetection detection;
    if (stream.detectFormat)
    {
        detection.templates = Templates();
    }
    else
    {
        format = stream.source.format;
    }
    if (addsToRows)
    {
        mModel.AppendStreaming(
            std::move(stream.producer), std::move(lines), MakeParserOptions(), std::move(format), {}, detection
        );
        mModel.SetRetentionCap(retention);
    }
    else
    {
        mModel.BeginStreaming(
            std::move(stream.producer),
            std::move(lines),
            MakeParserOptions(),
            std::move(format),
            {},
            detection,
            retention
        );
    }
    // A stream has no end at which it would be listed.
    (void)mSession.SaveSnapshot(SessionStore::Listing::MoveToTop);
}

void SessionLoader::Finish(StreamingResult result)
{
    const bool wasLive = mSource->IsLive();
    mAddsToRows = false;
    mModel.RefreshColumnHealth();
    ReportOpenErrors();
    // A live source can be started again.
    if (result == StreamingResult::Failed && !wasLive)
    {
        // There are no rows to describe. The saved session still names the source.
        mSession.ForgetSavedSession();
        mSource->Forget();
    }
    else
    {
        mSource->Finish();
    }
    KeepOpenedMergedLogs();
    mSession.ApplyWaitingSort();
    if (result == StreamingResult::Success && loglib::CanReopen(mSource->Descriptor()))
    {
        (void)mSession.SaveSnapshot(SessionStore::Listing::MoveToTop);
    }
    emit loadingFinished();
}
