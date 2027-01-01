#include "models/log_model.hpp"

#include "models/anchor_manager.hpp"
#include "models/column_alignment.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/line_source.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QCoreApplication>
#include <QFutureWatcher>
#include <QMetaObject>
#include <QModelIndex>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QVariant>
#include <QtConcurrent/QtConcurrent>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace logapp
{

LogModel::LogModel(const ThemeControl &theme, QObject *parent, AnchorManager *anchors, HighlightRuleSet *highlights)
    : LogModel(theme, parent, QtStreamingLogSink::PENDING_CAPACITY_DEFAULT, anchors, highlights)
{
}

LogModel::LogModel(
    const ThemeControl &theme,
    QObject *parent,
    std::size_t pendingCapacity,
    AnchorManager *anchors,
    HighlightRuleSet *highlights
)
    : QAbstractTableModel{parent},
      mAnchors(anchors),
      mRowAnchors(mLogTable, anchors),
      mLevelColumn(mLogTable, theme),
      mRowAppearance(mLogTable, mRowAnchors, mLevelColumn, highlights, theme),
      mHeaderAppearance(mLogTable, mLevelColumn, theme)
{
    qRegisterMetaType<StreamingResult>("StreamingResult");
    qRegisterMetaType<EnumColumnsChangeReason>("EnumColumnsChangeReason");
    // Required for queued worker→GUI delivery.
    qRegisterMetaType<loglib::SourceStatus>("loglib::SourceStatus");

    mSink = new QtStreamingLogSink(*this, this, pendingCapacity);
    mStreamingWatcher = new QFutureWatcher<void>(this);

    if (mAnchors != nullptr)
    {
        // Repaint only the rows of the anchor that changed. A changed note needs only a new tooltip.
        connect(mAnchors, &AnchorManager::anchorChanged, this, [this](const AnchorManager::Key &key) {
            AnnounceRowsOf(key, {Qt::BackgroundRole, Qt::ForegroundRole, Qt::ToolTipRole});
        });
        connect(mAnchors, &AnchorManager::anchorNoteChanged, this, [this](const AnchorManager::Key &key) {
            AnnounceRowsOf(key, {Qt::ToolTipRole});
        });
        connect(mAnchors, &AnchorManager::anchorsReset, this, [this] {
            AnnounceAllRows({Qt::BackgroundRole, Qt::ForegroundRole, Qt::ToolTipRole});
        });
    }
    if (highlights != nullptr)
    {
        // Repaint all rows, which happens rarely enough. The window follows rulesChanged itself for its message in the
        // status bar.
        connect(highlights, &HighlightRuleSet::matchesChanged, this, [this] {
            AnnounceAllRows({Qt::BackgroundRole, Qt::ForegroundRole, Qt::FontRole});
        });
    }
}

void LogModel::SetTimeZone(loglib::TimeZoneContext timeZone)
{
    loglib::TableTimeSettings settings = mLogTable.TimeSettings();
    settings.sourceTime.zone = timeZone;
    settings.displayZone = std::move(timeZone);
    mLogTable.SetTimeSettings(std::move(settings));
}

const loglib::TimeZoneContext &LogModel::TimeZone() const noexcept
{
    return mLogTable.TimeSettings().displayZone;
}

LogModel::~LogModel()
{
    // Teardown order: producer stop → sink stop → join worker →
    // bump generation so any leftover queued lambdas short-circuit.
    if (loglib::BytesProducer *producer = ActiveProducer(); producer != nullptr)
    {
        producer->Stop();
    }
    if (mSink)
    {
        mSink->RequestStop();
    }
    if (mStreamingWatcher)
    {
        // Elsewhere this would wait forever for the queued OnFinished.
        Q_ASSERT(QThread::currentThread() == thread());
        mStreamingWatcher->waitForFinished();
    }
    if (mSink)
    {
        mSink->DropPendingBatches();
    }
}

void LogModel::Reset()
{
    TeardownStreamingSessionInternal(/*resetTable=*/true);
}

void LogModel::StopAndKeepRows()
{
    TeardownStreamingSessionInternal(/*resetTable=*/false);
}

void LogModel::TeardownStreamingSessionInternal(bool resetTable)
{
    // The watcher can already report the end while OnFinished is still on its way to the GUI thread, so use the flag.
    const bool wasStreaming = mStreamingActive;
    mStreamingActive = false;

    if (loglib::BytesProducer *producer = ActiveProducer(); producer != nullptr)
    {
        producer->Stop();
    }
    if (mSink)
    {
        mSink->RequestStop();
    }
    if (mStreamingWatcher)
    {
        Q_ASSERT(QThread::currentThread() == thread());
        mStreamingWatcher->waitForFinished();
    }

    // When the rows are kept, take over what is still in the queue, so that no parsed row is lost. If OnFinished is
    // among it, streamingFinished has been emitted and the sink is no longer active.
    bool finishedAlreadyEmitted = false;
    if (!resetTable && mSink && mSink->IsActive())
    {
        QCoreApplication::sendPostedEvents(mSink, 0);
        // Backstop for batches enqueued before the worker exited.
        mSink->DrainNow();
        finishedAlreadyEmitted = !mSink->IsActive();
    }

    // Flush paused-buffer rows so Stop never silently discards them.
    if (mSink)
    {
        if (auto pending = mSink->TakePausedBuffer())
        {
            AppendBatch(std::move(*pending));
        }
    }

    if (mSink)
    {
        mSink->DropPendingBatches();
    }

    if (resetTable)
    {
        beginResetModel();

        mLogTable.Reset();
        // The worker has joined, so nothing reads through the producer any more.
        mProducer.reset();
        mErrorCount = 0;
        mStreamingErrors.clear();
        mLastReportedShutdownDropCount = 0;
        // Reset the Goto Timestamp fast-path guards so a fresh
        // session does not inherit a prior "non-monotonic" verdict.
        mTimestampsMonotonic = true;
        mLastAppendedTimestampMicros.reset();
        mRowAnchors.ForgetSources();
        // Drop stale mismatch badges before the reset settles.
        RefreshColumnHealth();
        mLevelColumn.Forget();

        endResetModel();

        emit lineCountChanged(0);
        emit errorCountChanged(0);

        // The window has already removed the anchors when it opens another log. This is for other callers.
        if (mAnchors != nullptr)
        {
            mAnchors->ClearAll();
        }
    }

    // The OnFinished of the worker will be ignored now, so tell the window that the parse is over. Skip it if the queue
    // already contained the end.
    if (wasStreaming && !finishedAlreadyEmitted)
    {
        emit streamingFinished(StreamingResult::Cancelled);
    }
}

void LogModel::BeginStreamingShared(std::unique_ptr<loglib::LineSource> source)
{
    beginResetModel();
    // A new session starts without the previous producer; a live stream sets its own after this.
    mProducer.reset();

    mRowAnchors.ForgetSources();

    mLogTable.Reset();
    if (source != nullptr)
    {
        mLogTable.AddSource(std::move(source));
    }
    mRowAnchors.AddNewSources();
    mLevelColumn.Forget();

    mErrorCount = 0;
    mStreamingErrors.clear();
    mLastReportedShutdownDropCount = 0;
    // The new rows have no order yet, as in TeardownStreamingSessionInternal.
    mTimestampsMonotonic = true;
    mLastAppendedTimestampMicros.reset();

    // Every new session starts unbounded. Live-tail re-applies its
    // retention cap after returning; static paths leave it at 0.
    mRetentionCap = 0;
    if (mSink)
    {
        mSink->SetRetentionCap(0);
    }

    endResetModel();

    emit lineCountChanged(0);
    emit errorCountChanged(0);

    mStreamingActive = true;
}

loglib::BytesProducer *LogModel::ActiveProducer() noexcept
{
    // Teardown must stop the producer before resetting the table or an I/O-blocked worker may not unblock.
    return mProducer.get();
}

std::size_t LogModel::DroppedByteCount() const noexcept
{
    return mProducer ? mProducer->DroppedByteCount() : 0;
}

void LogModel::SetLogger(jspdlog::json_logger logger)
{
    mLog = std::move(logger);
}

namespace
{

/**
 * Runs the body of a worker and makes sure that the sink is finished once.
 *
 * Loglib finishes the sink itself if a parse throws. Code before the parse can throw too, such as the detection of the
 * format. This function then sends the error as a last batch and finishes the sink, so the window is always told that
 * the parse ended.
 */
template <class Body>
void RunParserWorkerWithBoundary(QtStreamingLogSink *sink, const jspdlog::json_logger &log, Body &&workerBody)
{
    const auto finishWithError = [sink](std::string message) {
        if (sink->OnFinishedCalled())
        {
            return;
        }
        loglib::RowBatch errorBatch;
        errorBatch.errors.push_back(loglib::ParseError{.message = std::move(message)});
        sink->OnBatch(std::move(errorBatch));
        sink->OnFinished(false);
    };
    try
    {
        std::forward<Body>(workerBody)();
    }
    catch (const std::exception &e)
    {
        log.warn(e, "parsing failed");
        finishWithError(std::string("Streaming parse failed: ") + e.what());
    }
    catch (...)
    {
        log.warn(std::current_exception(), "parsing failed");
        finishWithError("Streaming parse failed: unknown exception");
    }
}

} // namespace

loglib::StopToken LogModel::BeginStreamingForSyncTest(std::unique_ptr<loglib::LineSource> source)
{
    Q_ASSERT(mStreamingWatcher == nullptr || !mStreamingWatcher->isRunning());

    BeginStreamingShared(std::move(source));

    return mSink->Arm();
}

loglib::StopToken LogModel::BeginStreaming(
    std::unique_ptr<loglib::FileLineSource> source, std::function<void(loglib::StopToken)> parseCallable
)
{
    const loglib::StopToken stopToken = BeginStreamingForSyncTest(std::move(source));

    if (!parseCallable)
    {
        // Synchronous-driven test: leave the watcher idle.
        return stopToken;
    }

    QtStreamingLogSink *sinkForWorker = mSink;
    auto callable = std::move(parseCallable);
    const QFuture<void> future =
        QtConcurrent::run([sinkForWorker, stopToken, log = mLog, callable = std::move(callable)] {
            RunParserWorkerWithBoundary(sinkForWorker, log, [&] { callable(stopToken); });
        });

    mStreamingWatcher->setFuture(future);
    return stopToken;
}

loglib::StopToken LogModel::AppendStreaming(
    std::unique_ptr<loglib::FileLineSource> source, std::function<void(loglib::StopToken)> parseCallable
)
{
    Q_ASSERT(source);
    Q_ASSERT(mStreamingWatcher == nullptr || !mStreamingWatcher->isRunning());

    mLogTable.AddSource(std::move(source));

    // Files are never trimmed, even if the preference was recorded or a live stream ran here before.
    mRetentionCap = 0;
    mSink->SetRetentionCap(0);

    // Work out the locator of the new source, so that painting does not have to.
    mRowAnchors.AddNewSources();

    // Arm the sink for the new worker. The rows and counters stay.
    const loglib::StopToken stopToken = mSink->Arm();
    mStreamingActive = true;

    if (!parseCallable)
    {
        return stopToken;
    }

    QtStreamingLogSink *sinkForWorker = mSink;
    auto callable = std::move(parseCallable);
    const QFuture<void> future =
        QtConcurrent::run([sinkForWorker, stopToken, log = mLog, callable = std::move(callable)] {
            RunParserWorkerWithBoundary(sinkForWorker, log, [&] { callable(stopToken); });
        });

    mStreamingWatcher->setFuture(future);
    return stopToken;
}

void LogModel::StartLiveWorker(
    loglib::StreamLineSource &source,
    loglib::ParserOptions options,
    std::optional<loglib::FormatSpec> format,
    std::string readAhead,
    loglib::StreamDetection detection
)
{
    QtStreamingLogSink *sinkForWorker = mSink;
    loglib::StreamLineSource *sourcePtr = &source;

    // The producer calls back on its own thread. Queue the signals for the GUI thread. The QPointer covers a model that
    // is deleted meanwhile.
    const QPointer<LogModel> self(this);
    if (loglib::BytesProducer *producer = mProducer.get(); producer != nullptr)
    {
        producer->SetRotationCallback([self]() {
            if (!self)
            {
                return;
            }
            QMetaObject::invokeMethod(
                self.data(),
                [self]() {
                    if (self)
                    {
                        emit self->rotationDetected();
                    }
                },
                Qt::QueuedConnection
            );
        });
        producer->SetStatusCallback([self](loglib::SourceStatus status) {
            if (!self)
            {
                return;
            }
            QMetaObject::invokeMethod(
                self.data(),
                [self, status]() {
                    if (self)
                    {
                        emit self->sourceStatusChanged(status);
                    }
                },
                Qt::QueuedConnection
            );
        });
    }

    if (!format.has_value())
    {
        // Detection reports from the worker thread; queue it to the model's thread. The model may have a new source by
        // the time the report arrives, and that one must not get the format of this stream.
        detection.onDetected = [self, producer = std::weak_ptr(mProducer)](const loglib::FormatSpec &detected) {
            QMetaObject::invokeMethod(
                self.data(),
                [self, producer, found = detected] {
                    if (const auto current = producer.lock(); self && current != nullptr && self->mProducer == current)
                    {
                        emit self->streamFormatDetected(found);
                    }
                },
                Qt::QueuedConnection
            );
        };
    }

    const QFuture<void> future = QtConcurrent::run([sinkForWorker,
                                                    sourcePtr,
                                                    producerForWorker = mProducer,
                                                    capturedOptions = std::move(options),
                                                    capturedFormat = std::move(format),
                                                    capturedReadAhead = std::move(readAhead),
                                                    capturedDetection = std::move(detection),
                                                    log = mLog] mutable {
        RunParserWorkerWithBoundary(sinkForWorker, log, [&] {
            Q_ASSERT(producerForWorker);
            if (capturedFormat.has_value())
            {
                loglib::ParseStream(
                    *producerForWorker,
                    *sourcePtr,
                    *capturedFormat,
                    *sinkForWorker,
                    capturedOptions,
                    std::move(capturedReadAhead)
                );
                return;
            }
            static_cast<void>(loglib::DetectAndParseStream(
                *producerForWorker,
                *sourcePtr,
                *sinkForWorker,
                capturedOptions,
                capturedDetection,
                std::move(capturedReadAhead)
            ));
        });
    });

    mStreamingWatcher->setFuture(future);
}

loglib::StopToken LogModel::AppendStreaming(
    std::shared_ptr<loglib::BytesProducer> producer,
    std::unique_ptr<loglib::StreamLineSource> source,
    loglib::ParserOptions options,
    std::optional<loglib::FormatSpec> format,
    std::string readAhead,
    loglib::StreamDetection detection
)
{
    Q_ASSERT(source);
    Q_ASSERT(mStreamingWatcher == nullptr || !mStreamingWatcher->isRunning());

    loglib::StreamLineSource *streamSourcePtr = source.get();

    // Preserve the static prefix while appending the tail.
    mLogTable.AddSource(std::move(source));
    mProducer = std::move(producer);

    mRowAnchors.AddNewSources();

    // Arm a new generation without resetting rows or counters.
    const loglib::StopToken stopToken = mSink->Arm();
    options.stopToken = stopToken;
    mStreamingActive = true;

    StartLiveWorker(
        *streamSourcePtr, std::move(options), std::move(format), std::move(readAhead), std::move(detection)
    );
    return stopToken;
}

loglib::StopToken LogModel::BeginStreaming(
    std::shared_ptr<loglib::BytesProducer> producer,
    std::unique_ptr<loglib::StreamLineSource> source,
    loglib::ParserOptions options,
    std::optional<loglib::FormatSpec> format,
    std::string readAhead,
    loglib::StreamDetection detection,
    size_t retentionCap
)
{
    Q_ASSERT(source);
    Q_ASSERT(retentionCap > 0);
    Q_ASSERT(mStreamingWatcher == nullptr || !mStreamingWatcher->isRunning());

    loglib::StreamLineSource *streamSourcePtr = source.get();
    BeginStreamingShared(std::move(source));
    mProducer = std::move(producer);

    // Arm the sink + apply retention BEFORE wiring producer callbacks
    // so a synchronous status replay lands on a fully-initialized model.
    const loglib::StopToken stopToken = mSink->Arm();
    options.stopToken = stopToken;

    mRetentionCap = retentionCap;
    mSink->SetRetentionCap(mRetentionCap);

    StartLiveWorker(
        *streamSourcePtr, std::move(options), std::move(format), std::move(readAhead), std::move(detection)
    );
    return stopToken;
}

void LogModel::AppendBatch(loglib::RowBatch batch)
{
    // If the batch alone is larger than the cap, drop its start before it reaches the table. Removing the rows again
    // would take longer.
    if (mRetentionCap != 0 && batch.lines.size() > mRetentionCap)
    {
        const size_t toDrop = batch.lines.size() - mRetentionCap;
        batch.lines.erase(batch.lines.begin(), batch.lines.begin() + static_cast<std::ptrdiff_t>(toDrop));
        batch.firstLineNumber += toDrop;
    }

    const int oldRowCount = static_cast<int>(mLogTable.RowCount());
    const int oldColumnCount = static_cast<int>(mLogTable.ColumnCount());

    // Qt wants to know about new rows and columns before they exist, so ask the table what the batch will add. Announce
    // the columns first, because views read them for the new rows.
    const auto preview = mLogTable.PreviewAppend(batch);
    const int newColumnCount = static_cast<int>(preview.newColumnCount);
    int newRowCount = static_cast<int>(preview.newRowCount);

    // FIFO eviction: drop oldest rows before inserting the new batch
    // (remove → insert).
    int dropCount = 0;
    if (mRetentionCap != 0 && newRowCount > 0 && std::cmp_greater(newRowCount, mRetentionCap))
    {
        dropCount = newRowCount - static_cast<int>(mRetentionCap);
        dropCount = std::min(dropCount, oldRowCount);
    }

    if (dropCount > 0)
    {
        // Read the keys of the anchors while their rows exist. Remove the anchors only after the rows are gone, because
        // the signal makes listeners read the model.
        std::vector<AnchorManager::Key> evictedAnchorKeys = mRowAnchors.AnchoredKeysBefore(dropCount);
        beginRemoveRows(QModelIndex(), 0, dropCount - 1);
        mLogTable.EvictPrefixRows(static_cast<size_t>(dropCount));
        endRemoveRows();
        if (!evictedAnchorKeys.empty())
        {
            // Remove them together, which gives a single signal.
            mAnchors->RemoveAnchors(evictedAnchorKeys);
        }
        newRowCount -= dropCount;
    }

    const int currentRowCount = static_cast<int>(mLogTable.RowCount());
    const bool columnsGrew = newColumnCount > oldColumnCount;
    const bool rowsGrew = newRowCount > currentRowCount;

    if (columnsGrew)
    {
        beginInsertColumns(QModelIndex(), oldColumnCount, newColumnCount - 1);
    }
    if (rowsGrew)
    {
        beginInsertRows(QModelIndex(), currentRowCount, newRowCount - 1);
    }

    loglib::LogTable::AppendBatchResult appendResult = mLogTable.AppendBatch(std::move(batch));
    const auto capturedErrorCount = static_cast<qsizetype>(appendResult.errors.size());
    AppendStreamingErrors(appendResult.errors);

    // Monotonicity guard for the Goto Timestamp fast path. Cheap
    // (piggybacks on the O(N_batch) append) and no-op once the
    // flag has already flipped false.
    if (rowsGrew)
    {
        UpdateTimestampMonotonicity(currentRowCount, static_cast<int>(mLogTable.RowCount()));
    }

    // The rows are painted as soon as they are announced below, so be ready for new columns and sources.
    mLevelColumn.Forget();
    mRowAnchors.AddNewSources();

    // Views see the new rows now, but the change of an enumeration is announced only below. A filter that depends on it
    // can be wrong in between and is applied again then.
    if (rowsGrew)
    {
        endInsertRows();
    }
    if (columnsGrew)
    {
        endInsertColumns();
    }

    EmitColumnEvents(appendResult.events);
    ApplyColumnMoves(appendResult.columnMoves);
    AnnounceAlignment();

    mErrorCount += capturedErrorCount;
    emit lineCountChanged(static_cast<qsizetype>(newRowCount));
    if (capturedErrorCount > 0)
    {
        emit errorCountChanged(mErrorCount);
    }
}

void LogModel::EndStreaming(bool cancelled)
{
    mStreamingActive = false;

    // Look at all columns at the end, so that a short log gets its enumerations too. Emit the changes before
    // streamingFinished, so that the dictionaries are complete when listeners run.
    if (!cancelled)
    {
        loglib::LogTable::FinishTypeDetectionResult finalized = mLogTable.FinishTypeDetection();
        EmitColumnEvents(finalized.events);
        ApplyColumnMoves(finalized.columnMoves);
        AnnounceAlignment();

        if (!finalized.errors.empty())
        {
            const auto finalizeErrorCount = static_cast<qsizetype>(finalized.errors.size());
            AppendStreamingErrors(finalized.errors);
            mErrorCount += finalizeErrorCount;
            emit errorCountChanged(mErrorCount);
        }
    }

    // Failed is never reported here. An error at the end of a parse is in the error list.
    emit streamingFinished(cancelled ? StreamingResult::Cancelled : StreamingResult::Success);
}

void LogModel::AppendStreamingErrors(std::vector<loglib::ParseError> &errors)
{
    mStreamingErrors.reserve(mStreamingErrors.size() + errors.size());
    for (auto &error : errors)
    {
        mStreamingErrors.emplace_back(std::move(error));
    }
    errors.clear();
}

void LogModel::EmitColumnEvents(const std::vector<loglib::ColumnEvent> &events)
{
    // A column can have become the level column or stopped being it, and listeners ask for it.
    mLevelColumn.Forget();
    for (const loglib::ColumnEvent &event : events)
    {
        const int column = static_cast<int>(event.firstColumn);
        EnumColumnsChangeReason reason = EnumColumnsChangeReason::Grew;
        switch (event.kind)
        {
        case loglib::ColumnEvent::Kind::RowsRewritten:
            // Include EnumValueRole. When a column becomes an enumeration, its cells get an id even if their text stays
            // the same.
            emit dataChanged(
                index(0, column),
                index(rowCount() - 1, static_cast<int>(event.lastColumn)),
                {
                    Qt::DisplayRole,
                    static_cast<int>(LogModelItemDataRole::SortRole),
                    static_cast<int>(LogModelItemDataRole::EnumValueRole),
                }
            );
            continue;
        case loglib::ColumnEvent::Kind::EnumGrew:
            reason = EnumColumnsChangeReason::Grew;
            break;
        case loglib::ColumnEvent::Kind::EnumPromoted:
            reason = EnumColumnsChangeReason::Promoted;
            break;
        case loglib::ColumnEvent::Kind::EnumDemoted:
            reason = EnumColumnsChangeReason::Demoted;
            break;
        }
        emit enumColumnsChanged(reason, column);
    }
}

void LogModel::ApplyColumnMoves(const std::vector<loglib::ColumnMove> &moves)
{
    for (const loglib::ColumnMove &move : moves)
    {
        MoveColumn(static_cast<int>(move.from), static_cast<int>(move.to));
    }
}

void LogModel::AnnounceAlignment()
{
    std::vector<bool> numbers(static_cast<size_t>(columnCount()));
    for (int column = 0; column < columnCount(); ++column)
    {
        numbers[static_cast<size_t>(column)] = ColumnAlignment(mLogTable, column).isValid();
    }
    mNumberColumns.resize(numbers.size());
    // Listeners can read the model, so be done with the list first.
    const std::vector<bool> before = std::exchange(mNumberColumns, numbers);
    for (int column = 0; std::cmp_less(column, numbers.size()); ++column)
    {
        if (numbers[static_cast<size_t>(column)] == before[static_cast<size_t>(column)])
        {
            continue;
        }
        emit headerDataChanged(Qt::Horizontal, column, column);
        if (rowCount() > 0)
        {
            emit dataChanged(index(0, column), index(rowCount() - 1, column), {Qt::TextAlignmentRole});
        }
    }
}

int LogModel::rowCount(const QModelIndex &parent) const
{
    Q_UNUSED(parent);
    return static_cast<int>(mLogTable.RowCount());
}

int LogModel::columnCount(const QModelIndex &parent) const
{
    Q_UNUSED(parent);
    return static_cast<int>(mLogTable.ColumnCount());
}

QVariant LogModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || section < 0 || section >= columnCount())
    {
        return {};
    }
    return mHeaderAppearance.Value(section, role, ColumnHealth(section), mStreamingActive);
}

void LogModel::NotifyColumnEdited(int columnIndex)
{
    if (columnIndex < 0 || columnIndex >= columnCount())
    {
        return;
    }
    // The column may have become the level column or stopped being it.
    mLevelColumn.Forget();
    emit headerDataChanged(Qt::Horizontal, columnIndex, columnIndex);
    emit columnEdited(columnIndex);
    const int rows = rowCount();
    if (rows > 0)
    {
        emit dataChanged(
            index(0, columnIndex),
            index(rows - 1, columnIndex),
            {Qt::DisplayRole, Qt::BackgroundRole, Qt::ForegroundRole, Qt::FontRole}
        );
    }
    AnnounceAlignment();
}

void LogModel::ApplyColumnTypeEdit(int columnIndex, loglib::ColumnType newType, bool newAutoDetect)
{
    if (columnIndex < 0 || columnIndex >= columnCount())
    {
        return;
    }
    const auto &columnsBefore = mLogTable.Layout().Columns();
    const auto previousType = columnsBefore[static_cast<size_t>(columnIndex)].type;
    const bool previousAutoDetect = columnsBefore[static_cast<size_t>(columnIndex)].autoDetect;

    if (previousType == newType && previousAutoDetect == newAutoDetect)
    {
        return;
    }

    // The effective type may differ from newType, because converting and detecting can route elsewhere.
    const auto effectiveType = mLogTable.SetColumnType(static_cast<size_t>(columnIndex), newType, newAutoDetect);

    // Do it here too, because this can be called without NotifyColumnEdited.
    mLevelColumn.Forget();

    using Type = loglib::ColumnType;
    const bool wasEnumLike = previousType == Type::Enumeration || previousType == Type::Level;
    const bool isEnumLike = effectiveType == Type::Enumeration || effectiveType == Type::Level;
    // A column counts as promoted if it becomes an enumeration or turns from an enumeration into Level. It counts as
    // demoted if it stops being one or turns from Level into an enumeration.
    const bool isPromote =
        (!wasEnumLike && isEnumLike) || (previousType == Type::Enumeration && effectiveType == Type::Level);
    const bool isDemote =
        (wasEnumLike && !isEnumLike) || (previousType == Type::Level && effectiveType == Type::Enumeration);
    if (isPromote)
    {
        emit enumColumnsChanged(EnumColumnsChangeReason::Promoted, columnIndex);
    }
    else if (isDemote)
    {
        emit enumColumnsChanged(EnumColumnsChangeReason::Demoted, columnIndex);
    }

    AnnounceAlignment();

    // Encode / back-fill changed slot tags -- health cache is stale.
    RefreshColumnHealth();
}

std::optional<loglib::ColumnTypeHealth> LogModel::ColumnHealth(int section) const
{
    if (section < 0 || static_cast<size_t>(section) >= mColumnHealth.size())
    {
        return std::nullopt;
    }
    return mColumnHealth[static_cast<size_t>(section)];
}

void LogModel::SetColumnFilterDetails(std::vector<QStringList> perColumnTitles)
{
    if (const auto changed = mHeaderAppearance.SetFilterTitles(std::move(perColumnTitles)); changed.has_value())
    {
        emit headerDataChanged(Qt::Horizontal, changed->first, changed->second);
    }
}

void LogModel::RefreshColumnHealth()
{
    std::vector<loglib::ColumnTypeHealth> next = mLogTable.ComputeAllColumnTypeHealth();
    const size_t cols = next.size();
    if (next == mColumnHealth)
    {
        return;
    }
    mColumnHealth = std::move(next);
    if (cols > 0)
    {
        emit headerDataChanged(Qt::Horizontal, 0, static_cast<int>(cols) - 1);
    }
    emit columnHealthChanged();
}

const RowAnchors &LogModel::Anchors() const noexcept
{
    return mRowAnchors;
}

const LevelColumn &LogModel::LevelColumnInfo() const noexcept
{
    return mLevelColumn;
}

void LogModel::AnnounceRowsOf(const AnchorManager::Key &key, const QList<int> &roles)
{
    if (columnCount() <= 0)
    {
        return;
    }
    for (const int row : mRowAnchors.RowsOf(key))
    {
        emit dataChanged(index(row, 0), index(row, columnCount() - 1), roles);
    }
}

void LogModel::AnnounceAllRows(const QList<int> &roles)
{
    if (rowCount() > 0 && columnCount() > 0)
    {
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), roles);
    }
}

void LogModel::RefreshAllRowStyles()
{
    AnnounceAllRows({Qt::BackgroundRole, Qt::ForegroundRole, Qt::FontRole, Qt::DecorationRole});
}

bool LogModel::IsStyleOnlyRoleChange(const QList<int> &roles) noexcept
{
    if (roles.isEmpty())
    {
        // Qt's "I don't know what changed" sentinel; refresh conservatively.
        return false;
    }
    return std::ranges::all_of(roles, [](int role) {
        return role == Qt::BackgroundRole || role == Qt::ForegroundRole || role == Qt::FontRole ||
               role == Qt::DecorationRole || role == Qt::ToolTipRole || role == Qt::TextAlignmentRole;
    });
}

void LogModel::SetShowLevelIcons(bool show)
{
    if (mLevelColumn.WantsIcons() == show)
    {
        return;
    }
    mLevelColumn.SetWantsIcons(show);
    // The header may show other text above icons. These roles tell listeners that no value changed.
    const int column = mLevelColumn.Index();
    if (column < 0)
    {
        return;
    }
    emit headerDataChanged(Qt::Horizontal, column, column);
    if (rowCount() > 0)
    {
        emit dataChanged(index(0, column), index(rowCount() - 1, column), {Qt::DecorationRole, Qt::ToolTipRole});
    }
}

namespace
{

/** Returns a value in a form that Qt can compare. Text is copied, because the value may point into the mapped file. */
QVariant ToSortValue(const loglib::LogValue &value)
{
    return std::visit(
        [](const auto &content) -> QVariant {
            using T = std::decay_t<decltype(content)>;
            if constexpr (std::is_same_v<T, std::string> || std::is_same_v<T, std::string_view>)
            {
                return LogModel::ConvertToSingleLineCompactQString(content);
            }
            else if constexpr (std::is_same_v<T, int64_t>)
            {
                return QVariant::fromValue<qlonglong>(content);
            }
            else if constexpr (std::is_same_v<T, uint64_t>)
            {
                return QVariant::fromValue<qulonglong>(content);
            }
            else if constexpr (std::is_same_v<T, double> || std::is_same_v<T, bool>)
            {
                return {content};
            }
            else if constexpr (std::is_same_v<T, loglib::TimeStamp>)
            {
                return QVariant::fromValue<qint64>(content.time_since_epoch().count());
            }
            else
            {
                static_assert(std::is_same_v<T, std::monostate>, "non-exhaustive visitor!");
                return {};
            }
        },
        value
    );
}

} // namespace

QVariant LogModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount() || index.column() >= columnCount())
    {
        return {};
    }

    switch (role)
    {
    case Qt::DisplayRole:
        return ConvertToSingleLineCompactQString(
            mLogTable.FormattedValueAt(static_cast<size_t>(index.row()), static_cast<size_t>(index.column()))
        );

    case LogModelItemDataRole::SortRole:
        return ToSortValue(mLogTable.ValueAt(static_cast<size_t>(index.row()), static_cast<size_t>(index.column())));

    case LogModelItemDataRole::InsertionOrderRole:
        return {index.row()};

    case LogModelItemDataRole::CopyLine:
    {
        // The source tells whether the bytes are in the mapped file or in memory.
        const auto row = static_cast<size_t>(index.row());
        const auto &line = mLogTable.Data().Lines()[row];
        const loglib::LineSource *source = line.Source();
        const std::string raw = source != nullptr ? source->RawLine(line.LineId()) : std::string{};
        return {QString::fromStdString(raw)};
    }

    case LogModelItemDataRole::EnumValueRole:
    {
        // Only cells of an enumeration have an id. The filters read the table instead.
        const auto enumId =
            mLogTable.EnumValueIdAt(static_cast<size_t>(index.row()), static_cast<size_t>(index.column()));
        if (!enumId.has_value())
        {
            return {};
        }
        return QVariant::fromValue<qint32>(static_cast<qint32>(*enumId));
    }

    case LogModelItemDataRole::AnchorBrushRole:
        return mRowAppearance.AnchorColor(index.row());

    default:
        return mRowAppearance.Value(index.row(), index.column(), role);
    }
}

template <typename T> std::optional<std::pair<T, T>> LogModel::GetMinMaxValues(int column) const
{
    if (column < 0 || column >= columnCount() || rowCount() <= 0)
    {
        return std::nullopt;
    }

    const QVariant initialValue = data(index(0, column), LogModelItemDataRole::SortRole);
    if (!initialValue.isValid())
    {
        return std::nullopt;
    }

    auto minVal = initialValue.value<T>();
    auto maxVal = initialValue.value<T>();

    for (int row = 1; row < rowCount(); ++row)
    {
        const QVariant valueVariant = data(index(row, column), LogModelItemDataRole::SortRole);
        if (valueVariant.isValid())
        {
            const auto value = valueVariant.value<T>();
            if (value < minVal)
            {
                minVal = value;
            }
            if (value > maxVal)
            {
                maxVal = value;
            }
        }
    }

    return std::make_pair(minVal, maxVal);
}

template std::optional<std::pair<qint64, qint64>> LogModel::GetMinMaxValues<qint64>(int column) const;

const loglib::LogTable &LogModel::Table() const
{
    return mLogTable;
}

loglib::KeyIndex &LogModel::StreamKeys()
{
    return mLogTable.Keys();
}

loglib::LogTable &LogModel::Table()
{
    return mLogTable;
}

const loglib::LogData &LogModel::Data() const
{
    return mLogTable.Data();
}

const loglib::ColumnLayout &LogModel::Layout() const
{
    return mLogTable.Layout();
}

QtStreamingLogSink *LogModel::Sink()
{
    return mSink;
}

const std::vector<loglib::ParseError> &LogModel::StreamingErrors() const
{
    // Add an error for batches that were lost when the parse was stopped, so that the list of errors tells about them.
    // The error count is that of bad lines and leaves these out.
    if (mSink != nullptr)
    {
        const std::size_t dropped = mSink->BatchesDroppedDuringShutdown();
        if (dropped != mLastReportedShutdownDropCount)
        {
            const std::size_t delta = dropped - mLastReportedShutdownDropCount;
            mStreamingErrors.push_back(
                loglib::ParseError{
                    .message = std::string("Lost ") + std::to_string(delta) +
                               (delta == 1 ? " parsed batch" : " parsed batches") +
                               " between the parser and the GUI when the stream was stopped (back-pressure shutdown).",
                }
            );
            mLastReportedShutdownDropCount = dropped;
        }
    }
    return mStreamingErrors;
}

bool LogModel::IsStreamingActive() const noexcept
{
    return mStreamingActive;
}

void LogModel::SetRetentionCap(size_t cap)
{
    mRetentionCap = cap;
    if (mSink)
    {
        mSink->SetRetentionCap(cap);
    }

    if (cap == 0 || !mStreamingActive)
    {
        return;
    }

    const bool paused = mSink && mSink->IsPaused();
    const size_t visible = mLogTable.RowCount();

    if (!paused)
    {
        // Running: trim visible rows down to the new cap. Raising the
        // cap has no immediate effect.
        if (visible > cap)
        {
            const size_t dropCount = visible - cap;
            // Collect the anchors before the rows go and remove them afterwards, as in AppendBatch.
            std::vector<AnchorManager::Key> evictedAnchorKeys =
                mRowAnchors.AnchoredKeysBefore(static_cast<int>(dropCount));
            beginRemoveRows(QModelIndex(), 0, static_cast<int>(dropCount) - 1);
            mLogTable.EvictPrefixRows(dropCount);
            endRemoveRows();
            if (!evictedAnchorKeys.empty())
            {
                mAnchors->RemoveAnchors(evictedAnchorKeys);
            }
            emit lineCountChanged(static_cast<qsizetype>(mLogTable.RowCount()));
        }
        return;
    }

    // Paused: leave visible rows alone; trim the paused buffer so
    // visible + buffered <= cap.
    const size_t maxBuffered = (visible >= cap) ? 0 : (cap - visible);
    if (mSink)
    {
        mSink->TrimPausedBufferTo(maxBuffered);
    }
}

size_t LogModel::RetentionCap() const noexcept
{
    return mRetentionCap;
}

bool LogModel::TimestampsAreMonotonic() const noexcept
{
    return mTimestampsMonotonic;
}

void LogModel::UpdateTimestampMonotonicity(int firstNewRow, int endNewRow)
{
    // Cheapest guards first so the common "already flipped" / "no
    // time column" paths add nothing per batch.
    if (!mTimestampsMonotonic)
    {
        return;
    }
    if (firstNewRow >= endNewRow)
    {
        return;
    }
    const std::optional<std::size_t> timeColumn = loglib::FirstTimeColumnIndex(Layout());
    if (!timeColumn.has_value())
    {
        return;
    }
    const int timeCol = static_cast<int>(*timeColumn);

    // Compare each new row with the latest timestamp so far. The first one is also compared with the last timestamp of
    // the previous batch. Rows without a timestamp are skipped. One step back is enough to stop.
    const auto colIdx = static_cast<std::size_t>(timeCol);
    std::optional<int64_t> lastValidInBatch;
    int64_t runningMax = std::numeric_limits<int64_t>::min();
    for (int row = firstNewRow; row < endNewRow; ++row)
    {
        const auto ts = loglib::AsEpochMicroseconds(mLogTable.ValueAt(static_cast<std::size_t>(row), colIdx));
        if (!ts.has_value())
        {
            continue;
        }
        if (!lastValidInBatch.has_value())
        {
            // Compare with the previous batch before the first timestamp counts as the latest.
            if (mLastAppendedTimestampMicros.has_value() && *ts < *mLastAppendedTimestampMicros)
            {
                mTimestampsMonotonic = false;
                mLastAppendedTimestampMicros = ts;
                return;
            }
        }
        else if (*ts < runningMax)
        {
            mTimestampsMonotonic = false;
            mLastAppendedTimestampMicros = ts;
            return;
        }
        runningMax = *ts;
        lastValidInBatch = ts;
    }

    if (lastValidInBatch.has_value())
    {
        mLastAppendedTimestampMicros = lastValidInBatch;
    }
}

QString LogModel::ConvertToSingleLineCompactQString(std::string_view bytes)
{
    QString qString = QString::fromUtf8(bytes.data(), static_cast<qsizetype>(bytes.size()));
    qString.replace(QLatin1Char('\n'), QLatin1Char(' '));
    qString.replace(QLatin1Char('\r'), QLatin1Char(' '));
    return qString.simplified();
}

bool LogModel::IsSingleLineAsciiTrim(std::string_view bytes) noexcept
{
    // The conversion replaces line breaks with spaces, joins runs of white space and trims the ends. Refuse every text
    // that it would change.
    constexpr unsigned char ASCII_FIRST_NON_CONTROL = 0x20; // space; lower bytes are control.
    constexpr unsigned char ASCII_HIGH_BIT = 0x80;          // first non-ASCII byte.
    constexpr unsigned char ASCII_DEL = 0x7F;               // DEL is a control byte despite living at 0x7F.

    if (bytes.empty())
    {
        return true;
    }
    const auto first = static_cast<unsigned char>(bytes.front());
    if (first <= ASCII_FIRST_NON_CONTROL)
    {
        // Leading whitespace / control byte -- conversion would trim
        // or replace it.
        return false;
    }
    const auto last = static_cast<unsigned char>(bytes.back());
    if (last <= ASCII_FIRST_NON_CONTROL)
    {
        return false;
    }
    bool prevSpace = false;
    for (const char ch : bytes)
    {
        const auto c = static_cast<unsigned char>(ch);
        if (c >= ASCII_HIGH_BIT)
        {
            // The length can differ after decoding, so the bytes cannot be compared.
            return false;
        }
        if (c == ' ')
        {
            if (prevSpace)
            {
                // The conversion would join these spaces.
                return false;
            }
            prevSpace = true;
            continue;
        }
        if (c < ASCII_FIRST_NON_CONTROL || c == ASCII_DEL)
        {
            // The conversion would treat a control character as white space.
            return false;
        }
        prevSpace = false;
    }
    return true;
}

void LogModel::ReplaceLayout(loglib::ColumnLayout layout)
{
    // The row store is unchanged here.
    beginResetModel();
    mLogTable.SetLayout(std::move(layout));
    mLevelColumn.Forget();
    endResetModel();
}

bool LogModel::MoveColumn(int srcIndex, int destIndex)
{
    if (srcIndex == destIndex)
    {
        return false;
    }
    const int cols = columnCount();
    // The column ends up at destIndex, as in LogTable::MoveColumn.
    if (srcIndex < 0 || srcIndex >= cols || destIndex < 0 || destIndex >= cols)
    {
        return false;
    }
    // Qt wants the index in front of which the column goes, counted before the move. That is one more when the column
    // moves to the right.
    const int qtDestinationChild = (srcIndex < destIndex) ? destIndex + 1 : destIndex;
    if (!beginMoveColumns(QModelIndex(), srcIndex, srcIndex, QModelIndex(), qtDestinationChild))
    {
        return false;
    }
    // Filters name their column by keys, so they need no change.
    mLogTable.MoveColumn(static_cast<size_t>(srcIndex), static_cast<size_t>(destIndex));
    mLevelColumn.Forget();
    endMoveColumns();
    return true;
}

int FindColumnByKeys(const LogModel &model, const std::vector<std::string> &keys)
{
    if (keys.empty())
    {
        return -1;
    }
    const auto &columns = model.Layout().Columns();
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].keys == keys)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

} // namespace logapp
