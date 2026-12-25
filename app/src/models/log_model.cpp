#include "models/log_model.hpp"

#include "models/anchor_manager.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "settings/streaming_control.hpp"
#include "support/column_type_name.hpp"
#include "support/qstring_path.hpp"
#include "support/uuid_utils.hpp"
#include "theme/icon_loader.hpp"
#include "theme/theme_control.hpp"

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

#include <QApplication>
#include <QBrush>
#include <QColor>
#include <QCoreApplication>
#include <QFont>
#include <QFutureWatcher>
#include <QIcon>
#include <QMetaObject>
#include <QModelIndex>
#include <QPalette>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QThread>
#include <QToolTip>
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

LogModel::LogModel(QObject *parent, ThemeControl *theme, AnchorManager *anchors, HighlightRuleSet *highlights)
    : LogModel(parent, QtStreamingLogSink::PENDING_CAPACITY_DEFAULT, theme, anchors, highlights)
{
}

LogModel::LogModel(
    QObject *parent,
    std::size_t pendingCapacity,
    ThemeControl *theme,
    AnchorManager *anchors,
    HighlightRuleSet *highlights
)
    : QAbstractTableModel{parent}, mTheme(theme), mAnchors(anchors), mHighlights(highlights)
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
        connect(mAnchors, &AnchorManager::anchorChanged, this, &LogModel::RefreshRowsForAnchor);
        connect(mAnchors, &AnchorManager::anchorNoteChanged, this, &LogModel::RefreshTooltipRowsForAnchor);
        connect(mAnchors, &AnchorManager::anchorsReset, this, &LogModel::RefreshAllAnchorRows);
    }
    if (mHighlights != nullptr)
    {
        // Repaint all rows, which happens rarely enough. The window follows rulesChanged itself for its message in the
        // status bar.
        connect(mHighlights, &HighlightRuleSet::matchesChanged, this, &LogModel::RefreshAllHighlightRows);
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
        // A new source could get the address of an old one, so empty this too.
        mCanonicalLocatorCache.clear();
        // Drop stale mismatch badges before the reset settles.
        RefreshColumnHealth();
        mFirstLevelColumnCache = LEVEL_COLUMN_UNCACHED;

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

    // Drop cache entries for the about-to-be-released sources.
    mCanonicalLocatorCache.clear();

    mLogTable.Reset();
    if (source != nullptr)
    {
        mLogTable.AddSource(std::move(source));
    }
    // Cache the new source's canonical locator so the GUI hot
    // path stays allocation-free.
    PrewarmCanonicalLocatorCache();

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
    PrewarmCanonicalLocatorCache();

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

    PrewarmCanonicalLocatorCache();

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
    loglib::StreamDetection detection
)
{
    Q_ASSERT(source);
    Q_ASSERT(mStreamingWatcher == nullptr || !mStreamingWatcher->isRunning());

    loglib::StreamLineSource *streamSourcePtr = source.get();
    BeginStreamingShared(std::move(source));
    mProducer = std::move(producer);

    // Arm the sink + apply retention BEFORE wiring producer callbacks
    // so a synchronous status replay lands on a fully-initialized model.
    const loglib::StopToken stopToken = mSink->Arm();
    options.stopToken = stopToken;

    // A live tail always has a limit. Use the one from the preferences.
    size_t cap = StreamingControl::RetentionLines();
    if (cap == 0)
    {
        cap = loglib::DEFAULT_RETENTION_LINES;
    }
    mRetentionCap = cap;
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
        std::vector<AnchorManager::Key> evictedAnchorKeys = CollectAnchorKeysInPrefix(dropCount);
        beginRemoveRows(QModelIndex(), 0, dropCount - 1);
        mLogTable.EvictPrefixRows(static_cast<size_t>(dropCount));
        endRemoveRows();
        if (!evictedAnchorKeys.empty() && mAnchors != nullptr)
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

    // Note the level column. If the batch does not change it, the cached value is put back below. Until then it is
    // looked up again, because a listener could call data in the middle of the append.
    const int firstLevelColumnBefore = ComputeFirstLevelColumnIndex();
    mFirstLevelColumnCache = LEVEL_COLUMN_UNCACHED;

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

    // Defensive: today batches only add rows, but a future source-
    // bearing batch path must still see a warm cache.
    PrewarmCanonicalLocatorCache();

    // Restore the cache when the post-batch index didn't change;
    // otherwise leave it invalidated for lazy rebuild.
    const int firstLevelColumnAfter = ComputeFirstLevelColumnIndex();
    if (firstLevelColumnAfter == firstLevelColumnBefore)
    {
        mFirstLevelColumnCache = firstLevelColumnAfter;
    }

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

namespace
{
QString FormatTypeName(loglib::ColumnType type, bool autoDetect, bool awaitingDetection)
{
    if (autoDetect && type == loglib::ColumnType::Any)
    {
        // Detection left the column as Any because its values are of more than one kind.
        return awaitingDetection ? QStringLiteral("Any (autodetect)") : QStringLiteral("Any (mixed values)");
    }
    return logapp::ColumnTypeName(type);
}

QString BuildHeaderTooltip(
    const loglib::Column &column,
    bool awaitingDetection,
    std::optional<loglib::ColumnTypeHealth> health,
    const QStringList &filterTitles
)
{
    // Join only the parts there are, so that no empty lines appear.
    QStringList lines;
    if (!column.header.empty())
    {
        lines.append(QStringLiteral("<b>%1</b>").arg(QString::fromStdString(column.header).toHtmlEscaped()));
    }
    if (!column.keys.empty())
    {
        QStringList keys;
        keys.reserve(static_cast<int>(column.keys.size()));
        for (const auto &k : column.keys)
        {
            keys.append(QString::fromStdString(k).toHtmlEscaped());
        }
        lines.append(QStringLiteral("keys: %1").arg(keys.join(QStringLiteral(", "))));
    }
    lines.append(QStringLiteral("type: %1").arg(FormatTypeName(column.type, column.autoDetect, awaitingDetection)));
    QString tooltip = lines.join(QStringLiteral("<br/>"));

    // Filters section sits between metadata and the warning so the
    // warning stays the visually dominant trailing block.
    if (!filterTitles.isEmpty())
    {
        QStringList bullets;
        bullets.reserve(filterTitles.size());
        for (const auto &title : filterTitles)
        {
            bullets.append(QStringLiteral("&bull; %1").arg(title.toHtmlEscaped()));
        }
        tooltip += QStringLiteral("<br/><b>Filters:</b><br/>%1").arg(bullets.join(QStringLiteral("<br/>")));
    }

    if (health.has_value())
    {
        const size_t mismatched =
            health->presentSlots > health->matchingSlots ? health->presentSlots - health->matchingSlots : 0;
        if (mismatched > 0)
        {
            tooltip += QStringLiteral(
                           "<br/><span style=\"color:%3;\"><b>"
                           "%1 of %2 values do not match the configured type.</b></span>"
                           "<br/>Open Configuration Diagnostics to inspect or change the type."
            )
                           .arg(static_cast<qulonglong>(mismatched))
                           .arg(static_cast<qulonglong>(health->presentSlots))
                           .arg(ThemeControl::ErrorTextColorHex(QToolTip::palette().color(QPalette::ToolTipBase)));
        }
    }
    return tooltip;
}
} // namespace

QVariant LogModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || section < 0 || section >= columnCount())
    {
        return {};
    }

    if (role == Qt::DisplayRole)
    {
        // The theme decides what the header of an icon column shows. It can give a text, which may be empty, or an
        // icon, which then stands alone. Without either, the header of the column is used.
        if (IsLevelIconModeActive() && section == FirstLevelColumnIndex())
        {
            if (auto headerTextOverride = mTheme->LevelColumnHeaderTextOverride(); headerTextOverride.has_value())
            {
                return *headerTextOverride;
            }
            if (!mTheme->LevelColumnHeaderIcon().isNull())
            {
                return QString{};
            }
        }
        return QString::fromStdString(mLogTable.ColumnHeader(static_cast<size_t>(section)));
    }
    if (role == Qt::TextAlignmentRole)
    {
        // Center the icon above the centered icons of the cells. With a text from the theme the header keeps its usual
        // alignment.
        if (IsLevelIconModeActive() && section == FirstLevelColumnIndex())
        {
            if (!mTheme->LevelColumnHeaderTextOverride().has_value() && !mTheme->LevelColumnHeaderIcon().isNull())
            {
                return static_cast<int>(Qt::AlignCenter);
            }
        }
        return {};
    }
    if (role == Qt::ToolTipRole)
    {
        const auto &columns = mLogTable.Layout().Columns();
        const QStringList titles = (static_cast<size_t>(section) < mColumnFilterDetails.size())
                                       ? mColumnFilterDetails[static_cast<size_t>(section)]
                                       : QStringList{};
        return BuildHeaderTooltip(
            columns[static_cast<size_t>(section)],
            mLogTable.IsAwaitingDetection(static_cast<size_t>(section)),
            ColumnHealth(section),
            titles
        );
    }
    if (role == Qt::DecorationRole)
    {
        // Warning wins over the funnel: only one decoration fits
        // in a header cell and a type mismatch is more important.
        if (auto health = ColumnHealth(section); health.has_value())
        {
            const size_t mismatched =
                health->presentSlots > health->matchingSlots ? health->presentSlots - health->matchingSlots : 0;
            if (mismatched > 0)
            {
                return QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning);
            }
        }
        if (HasFilterForColumn(section))
        {
            if (!mFunnelIconAttempted)
            {
                // Draw the icon in the size of the header, so that it is not scaled at every paint. Remember that it
                // was tried even if the resource is missing.
                const QPalette appPalette = QApplication::palette();
                const QColor tint = appPalette.color(QPalette::Active, QPalette::WindowText);
                const qreal dpr = qApp->devicePixelRatio();
                int smallIconPx = 0;
                if (const QStyle *style = QApplication::style(); style != nullptr)
                {
                    smallIconPx = style->pixelMetric(QStyle::PM_SmallIconSize);
                }
                mFunnelIconCache =
                    icon_loader::MakeThemedIcon(QStringLiteral(":/icons/funnel.svg"), tint, smallIconPx, dpr);
                mFunnelIconAttempted = true;
            }
            return mFunnelIconCache;
        }
        // Theme identity icon: last in the priority chain, so
        // warning + funnel keep winning when they're firing.
        if (IsLevelIconModeActive() && section == FirstLevelColumnIndex())
        {
            const QIcon themed = mTheme->LevelColumnHeaderIcon();
            if (!themed.isNull())
            {
                return themed;
            }
        }
        return {};
    }
    return {};
}

void LogModel::NotifyColumnEdited(int columnIndex)
{
    if (columnIndex < 0 || columnIndex >= columnCount())
    {
        return;
    }
    // The column may have become the level column or stopped being it.
    mFirstLevelColumnCache = LEVEL_COLUMN_UNCACHED;
    emit headerDataChanged(Qt::Horizontal, columnIndex, columnIndex);
    const int rows = rowCount();
    if (rows > 0)
    {
        emit dataChanged(
            index(0, columnIndex),
            index(rows - 1, columnIndex),
            {Qt::DisplayRole, Qt::BackgroundRole, Qt::ForegroundRole, Qt::FontRole}
        );
    }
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
    mFirstLevelColumnCache = LEVEL_COLUMN_UNCACHED;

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
    const int cols = columnCount();
    if (cols <= 0)
    {
        // The model is being reset, which updates the header anyway.
        if (mColumnFilterDetails.empty())
        {
            return;
        }
        mColumnFilterDetails.clear();
        return;
    }

    // Normalize input length to current column count: trim extras,
    // pad with empty lists so cleared columns get reset.
    perColumnTitles.resize(static_cast<size_t>(cols));
    if (mColumnFilterDetails.size() != perColumnTitles.size())
    {
        mColumnFilterDetails.resize(perColumnTitles.size());
    }

    int firstChanged = -1;
    int lastChanged = -1;
    for (int i = 0; i < cols; ++i)
    {
        if (mColumnFilterDetails[static_cast<size_t>(i)] != perColumnTitles[static_cast<size_t>(i)])
        {
            if (firstChanged < 0)
            {
                firstChanged = i;
            }
            lastChanged = i;
        }
    }
    if (firstChanged < 0)
    {
        // Idempotent no-op: suppress the emit so row-storm signals
        // don't trigger redundant header repaints.
        return;
    }
    mColumnFilterDetails = std::move(perColumnTitles);
    emit headerDataChanged(Qt::Horizontal, firstChanged, lastChanged);
}

bool LogModel::HasFilterForColumn(int section) const noexcept
{
    if (section < 0 || static_cast<size_t>(section) >= mColumnFilterDetails.size())
    {
        return false;
    }
    return !mColumnFilterDetails[static_cast<size_t>(section)].isEmpty();
}

void LogModel::RefreshHeaderIcons()
{
    mFunnelIconCache = QIcon{};
    // Reset the latch so the next decoration query re-renders the
    // funnel against the new palette / DPR.
    mFunnelIconAttempted = false;
    // Re-emit only the contiguous range of filtered columns; the
    // rest don't show the funnel and need no repaint.
    int firstWith = -1;
    int lastWith = -1;
    for (size_t i = 0; i < mColumnFilterDetails.size(); ++i)
    {
        if (!mColumnFilterDetails[i].isEmpty())
        {
            if (firstWith < 0)
            {
                firstWith = static_cast<int>(i);
            }
            lastWith = static_cast<int>(i);
        }
    }
    if (firstWith < 0)
    {
        return;
    }
    emit headerDataChanged(Qt::Horizontal, firstWith, lastWith);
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

int LogModel::ComputeFirstLevelColumnIndex() const noexcept
{
    const auto &columns = Layout().Columns();
    for (size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].type == loglib::ColumnType::Level)
        {
            return static_cast<int>(i);
        }
    }
    return LEVEL_COLUMN_NONE;
}

std::optional<AnchorManager::KeyView> LogModel::AnchorKeyViewForRow(int row) const noexcept
{
    const std::span<const loglib::LogLine> lines = mLogTable.Data().Lines();
    if (row < 0 || static_cast<std::size_t>(row) >= lines.size())
    {
        return std::nullopt;
    }
    const loglib::LogLine &line = lines[static_cast<std::size_t>(row)];
    // Only looks up: PrewarmCanonicalLocatorCache fills the cache whenever the sources change. A source without a path
    // is not in it and gets an empty locator.
    const auto it = mCanonicalLocatorCache.find(line.Source());
    const std::string_view locator = it != mCanonicalLocatorCache.end() ? std::string_view(it->second) : "";
    return AnchorManager::KeyView{.locator = locator, .lineId = static_cast<uint64_t>(line.LineId())};
}

std::optional<AnchorManager::Key> LogModel::AnchorKeyForRow(int row) const noexcept
{
    const auto view = AnchorKeyViewForRow(row);
    if (!view.has_value())
    {
        return std::nullopt;
    }
    // Qt calls this while it paints and cannot unwind through a failed allocation, so that counts as no anchor.
    try
    {
        return AnchorManager::Key{.locator = std::string(view->locator), .lineId = view->lineId};
    }
    catch (...)
    {
        return std::nullopt;
    }
}

int LogModel::SourceRowForAnchorKey(const AnchorManager::Key &key) const noexcept
{
    const std::span<const loglib::LogLine> lines = mLogTable.Data().Lines();
    for (std::size_t i = 0; i < lines.size(); ++i)
    {
        // Compare the line id first, because it is cheap. Rows of other files can have the same id, so compare the
        // whole key next.
        if (static_cast<uint64_t>(lines[i].LineId()) != key.lineId)
        {
            continue;
        }
        const auto rowKey = AnchorKeyForRow(static_cast<int>(i));
        if (rowKey.has_value() && *rowKey == key)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

uint64_t LogModel::LineNumberForAnchor(std::string_view locator, uint64_t lineId) const noexcept
{
    // The line ids of a file start at zero, those of a stream at one.
    return IsStreamLocator(locator) ? lineId : lineId + 1;
}

bool LogModel::IsStreamLocator(std::string_view locator) const noexcept
{
    return std::ranges::any_of(mLogTable.Data().StreamSources(), [&](const loglib::LineSource *source) {
        const auto it = mCanonicalLocatorCache.find(source);
        return (it != mCanonicalLocatorCache.end() ? std::string_view(it->second) : std::string_view{}) == locator;
    });
}

std::optional<uint8_t> LogModel::AnchorSlotForRow(int row) const noexcept
{
    // Fast path: skip the key resolution + hashmap lookup entirely
    // when there are no anchors to look up.
    if (mAnchors == nullptr || mAnchors->Empty())
    {
        return std::nullopt;
    }
    const auto key = AnchorKeyViewForRow(row);
    return key.has_value() ? mAnchors->ColorFor(*key) : std::nullopt;
}

std::optional<QString> LogModel::AnchorNoteForRow(int row) const noexcept
{
    // Painting calls this for tooltips, and Qt cannot handle an exception there. Treat a lack of memory as no note.
    if (mAnchors == nullptr || mAnchors->Empty())
    {
        return std::nullopt;
    }
    try
    {
        const auto key = AnchorKeyForRow(row);
        if (!key.has_value())
        {
            return std::nullopt;
        }
        const auto note = mAnchors->NoteFor(*key);
        if (!note.has_value())
        {
            return std::nullopt;
        }
        return QString::fromStdString(*note);
    }
    catch (...)
    {
        return std::nullopt;
    }
}

void LogModel::PrewarmCanonicalLocatorCache()
{
    // Sources that are known already are skipped. A source never moves in memory, so its address can be the key.
    for (const auto &sourcePtr : mLogTable.Data().Sources())
    {
        const loglib::LineSource *source = sourcePtr.get();
        if (source == nullptr || source->Path().empty())
        {
            continue;
        }
        if (mCanonicalLocatorCache.contains(source))
        {
            continue;
        }
        // Preserve non-ASCII paths in Windows anchor keys.
        std::string canonical = loglib::MakePathKey(source->Path());
        mCanonicalLocatorCache.emplace(source, std::move(canonical));
    }
}

void LogModel::RefreshRowsForAnchor(const AnchorManager::Key &key)
{
    EmitRolesForAnchorKey(key, {Qt::BackgroundRole, Qt::ForegroundRole, Qt::ToolTipRole});
}

void LogModel::RefreshTooltipRowsForAnchor(const AnchorManager::Key &key)
{
    // Only the tooltip changes, so listeners that care about values can ignore this.
    EmitRolesForAnchorKey(key, {Qt::ToolTipRole});
}

void LogModel::EmitRolesForAnchorKey(const AnchorManager::Key &key, const QList<int> &roles)
{
    const int cols = columnCount();
    if (cols <= 0)
    {
        return;
    }
    // Look at every row. Users set anchors one at a time, and an index from keys to rows would have to follow every
    // append. Compare the line id first, because it is cheap.
    const std::span<const loglib::LogLine> lines = mLogTable.Data().Lines();
    for (size_t i = 0; i < lines.size(); ++i)
    {
        if (static_cast<uint64_t>(lines[i].LineId()) != key.lineId)
        {
            continue;
        }
        const auto rowKey = AnchorKeyForRow(static_cast<int>(i));
        if (!rowKey.has_value() || *rowKey != key)
        {
            continue;
        }
        const QModelIndex topLeft = index(static_cast<int>(i), 0);
        const QModelIndex bottomRight = index(static_cast<int>(i), cols - 1);
        emit dataChanged(topLeft, bottomRight, roles);
    }
}

void LogModel::RefreshAllAnchorRows()
{
    const int rows = rowCount();
    const int cols = columnCount();
    if (rows <= 0 || cols <= 0)
    {
        return;
    }
    emit dataChanged(index(0, 0), index(rows - 1, cols - 1), {Qt::BackgroundRole, Qt::ForegroundRole, Qt::ToolTipRole});
}

void LogModel::RefreshAllHighlightRows()
{
    const int rows = rowCount();
    const int cols = columnCount();
    if (rows <= 0 || cols <= 0)
    {
        return;
    }
    // Include FontRole: rules can bold / italicise, so a rule
    // change needs to repaint the font layer too. Anchor-only
    // refreshes stick to Background + Foreground.
    emit dataChanged(index(0, 0), index(rows - 1, cols - 1), {Qt::BackgroundRole, Qt::ForegroundRole, Qt::FontRole});
}

void LogModel::RefreshAllRowStyles()
{
    const int rows = rowCount();
    const int cols = columnCount();
    if (rows <= 0 || cols <= 0)
    {
        return;
    }
    // FontRole rides along: themes can bold/italicise per level.
    // DecorationRole too: a theme flip can swap or add/remove
    // level-cell icons.
    emit dataChanged(
        index(0, 0),
        index(rows - 1, cols - 1),
        {Qt::BackgroundRole, Qt::ForegroundRole, Qt::FontRole, Qt::DecorationRole}
    );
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
               role == Qt::DecorationRole || role == Qt::ToolTipRole;
    });
}

std::vector<AnchorManager::Key> LogModel::CollectAnchorKeysInPrefix(int dropCount) const
{
    std::vector<AnchorManager::Key> keys;
    if (mAnchors == nullptr || dropCount <= 0 || mAnchors->Empty())
    {
        return keys;
    }
    keys.reserve(static_cast<std::size_t>(dropCount));
    for (int row = 0; row < dropCount; ++row)
    {
        if (auto key = AnchorKeyForRow(row); key.has_value())
        {
            keys.push_back(std::move(*key));
        }
    }
    return keys;
}

std::optional<loglib::LogLevel> LogModel::LevelForRow(int row) const noexcept
{
    const int levelCol = FirstLevelColumnIndex();
    if (levelCol < 0 || row < 0)
    {
        return std::nullopt;
    }
    return mLogTable.LevelAt(static_cast<size_t>(row), static_cast<size_t>(levelCol));
}

std::optional<loglib::LogLevel> LogModel::DisplayLevelForRow(int row) const noexcept
{
    const int levelCol = FirstLevelColumnIndex();
    if (levelCol < 0 || row < 0)
    {
        return std::nullopt;
    }
    return mLogTable.LevelOrUnknownAt(static_cast<size_t>(row), static_cast<size_t>(levelCol));
}

int LogModel::FirstLevelColumnIndex() const noexcept
{
    if (mFirstLevelColumnCache == LEVEL_COLUMN_UNCACHED)
    {
        mFirstLevelColumnCache = ComputeFirstLevelColumnIndex();
    }
    // This is LEVEL_COLUMN_NONE if there is none, and never LEVEL_COLUMN_UNCACHED.
    return mFirstLevelColumnCache;
}

void LogModel::SetShowLevelIcons(bool show)
{
    if (mShowLevelIcons == show)
    {
        return;
    }
    mShowLevelIcons = show;
    // Nudge the view: an icon-mode-only header text override may
    // need to pop in/out, and cell decoration / tooltip flip with
    // the mode. Both roles are style-only so value listeners
    // (find cache, record-detail) correctly skip this emit.
    const int levelCol = FirstLevelColumnIndex();
    if (levelCol >= 0)
    {
        emit headerDataChanged(Qt::Horizontal, levelCol, levelCol);
        const int rows = rowCount();
        if (rows > 0)
        {
            emit dataChanged(index(0, levelCol), index(rows - 1, levelCol), {Qt::DecorationRole, Qt::ToolTipRole});
        }
    }
}

bool LogModel::IsLevelIconModeActive() const noexcept
{
    return mShowLevelIcons && mTheme != nullptr && mTheme->HasLevelColumnOverride();
}

QVariant LogModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount() || index.column() >= columnCount())
    {
        return {};
    }

    // Each of these roles looks up the level of the row. The font role is skipped if the theme has no special fonts.
    switch (role)
    {
    case Qt::DisplayRole:
        return ConvertToSingleLineCompactQString(
            mLogTable.FormattedValueAt(static_cast<size_t>(index.row()), static_cast<size_t>(index.column()))
        );

    case Qt::BackgroundRole:
    {
        if (mTheme == nullptr)
        {
            return {};
        }
        // An anchor wins over the level color. The check for no anchors keeps the usual case fast.
        if (mAnchors != nullptr && !mAnchors->Empty())
        {
            const auto key = AnchorKeyForRow(index.row());
            if (key.has_value())
            {
                if (const auto colorIndex = mAnchors->ColorFor(*key); colorIndex.has_value())
                {
                    const QBrush brush = mTheme->AnchorBrushFor(*colorIndex, Qt::BackgroundRole);
                    if (brush.style() != Qt::NoBrush)
                    {
                        return QVariant(brush);
                    }
                }
            }
        }
        // Highlight overlay: sits between anchors and the level
        // brush. Rules can override the level tint but anchors win.
        if (mHighlights != nullptr && mHighlights->HasActiveRules())
        {
            if (const auto ruleIndex = mHighlights->LastMatchFor(static_cast<std::size_t>(index.row())))
            {
                const auto &rule = mHighlights->Rules()[*ruleIndex];
                if (rule.style.backgroundIndex != 0)
                {
                    const QBrush brush = mTheme->HighlightBrushFor(rule.style.backgroundIndex, Qt::BackgroundRole);
                    if (brush.style() != Qt::NoBrush)
                    {
                        return QVariant(brush);
                    }
                }
            }
        }
        const std::optional<loglib::LogLevel> level = LevelForRow(index.row());
        if (!level.has_value())
        {
            return {};
        }
        const QBrush brush = mTheme->BackgroundFor(*level);
        return brush.style() != Qt::NoBrush ? QVariant(brush) : QVariant{};
    }

    case Qt::ForegroundRole:
    {
        if (mTheme == nullptr)
        {
            return {};
        }
        // Mirrors the BackgroundRole anchor overlay.
        if (mAnchors != nullptr && !mAnchors->Empty())
        {
            const auto key = AnchorKeyForRow(index.row());
            if (key.has_value())
            {
                if (const auto colorIndex = mAnchors->ColorFor(*key); colorIndex.has_value())
                {
                    const QBrush brush = mTheme->AnchorBrushFor(*colorIndex, Qt::ForegroundRole);
                    if (brush.style() != Qt::NoBrush)
                    {
                        return QVariant(brush);
                    }
                }
            }
        }
        // Highlight overlay -- mirrors the Background branch.
        if (mHighlights != nullptr && mHighlights->HasActiveRules())
        {
            if (const auto ruleIndex = mHighlights->LastMatchFor(static_cast<std::size_t>(index.row())))
            {
                const auto &rule = mHighlights->Rules()[*ruleIndex];
                if (rule.style.foregroundIndex != 0)
                {
                    const QBrush brush = mTheme->HighlightBrushFor(rule.style.foregroundIndex, Qt::ForegroundRole);
                    if (brush.style() != Qt::NoBrush)
                    {
                        return QVariant(brush);
                    }
                }
            }
        }
        const std::optional<loglib::LogLevel> level = LevelForRow(index.row());
        if (!level.has_value())
        {
            return {};
        }
        const QBrush brush = mTheme->ForegroundFor(*level);
        return brush.style() != Qt::NoBrush ? QVariant(brush) : QVariant{};
    }

    case Qt::FontRole:
    {
        // Highlight bold/italic applies even when no level is
        // styled, so check highlights first (skipped entirely on
        // rule-free sessions).
        if (mHighlights != nullptr && mHighlights->HasActiveRules())
        {
            if (const auto ruleIndex = mHighlights->LastMatchFor(static_cast<std::size_t>(index.row())))
            {
                const auto &rule = mHighlights->Rules()[*ruleIndex];
                if (rule.style.bold || rule.style.italic)
                {
                    QFont font = qApp->font();
                    // Compose on top of the level font so the
                    // level's serif/weight survives the rule.
                    if (mTheme != nullptr)
                    {
                        if (const auto level = LevelForRow(index.row()); level.has_value())
                        {
                            font = mTheme->FontFor(*level);
                        }
                    }
                    if (rule.style.bold)
                    {
                        font.setBold(true);
                    }
                    if (rule.style.italic)
                    {
                        font.setItalic(true);
                    }
                    return font;
                }
            }
        }
        // Skip the per-cell resolve when no level is styled.
        // Per-level check is still needed below for themes that
        // style only some levels.
        if (mTheme == nullptr || !mTheme->HasAnyFontStyle())
        {
            return {};
        }
        const std::optional<loglib::LogLevel> level = LevelForRow(index.row());
        if (!level.has_value() || !mTheme->HasFontStyle(*level))
        {
            return {};
        }
        return mTheme->FontFor(*level);
    }

    case Qt::DecorationRole:
    {
        // Cheap gate first so non-level cells skip the level
        // resolve entirely.
        if (!IsLevelIconModeActive())
        {
            return {};
        }
        const int levelCol = FirstLevelColumnIndex();
        if (levelCol < 0 || index.column() != levelCol)
        {
            return {};
        }
        // An unknown level gets an icon of its own. A missing one stays blank.
        const auto level = DisplayLevelForRow(index.row());
        if (!level.has_value())
        {
            return {};
        }
        const QIcon icon = mTheme->IconFor(*level);
        return icon.isNull() ? QVariant{} : QVariant(icon);
    }

    case Qt::ToolTipRole:
    {
        // Build the tooltip as rich text. Qt guesses from the text whether it is, and guesses wrong for a note with an
        // ampersand. All text from the user therefore has to be escaped.
        QString anchorTooltip;
        if (mAnchors != nullptr && !mAnchors->Empty())
        {
            // Painting calls this for tooltips, and Qt cannot handle an exception there. Show no tooltip if memory runs
            // out.
            try
            {
                if (const auto key = AnchorKeyForRow(index.row()); key.has_value())
                {
                    if (const auto note = mAnchors->NoteFor(*key); note.has_value() && !note->empty())
                    {
                        anchorTooltip = tr("Anchor: %1").arg(QString::fromStdString(*note).toHtmlEscaped());
                    }
                }
            }
            catch (...)
            {
                anchorTooltip.clear();
            }
        }

        // Level tooltip: only in icon mode (in text mode the cell
        // already shows the raw value; a canonical name would just
        // shadow it with different casing).
        QString levelTooltip;
        if (IsLevelIconModeActive())
        {
            const int levelCol = FirstLevelColumnIndex();
            if (levelCol >= 0 && index.column() == levelCol)
            {
                // The cell shows only an icon, so the tooltip names the level, also an unknown one.
                if (const auto level = DisplayLevelForRow(index.row()); level.has_value())
                {
                    // Canonical level names are ASCII today; escape
                    // defensively so future additions stay safe.
                    levelTooltip = QString::fromUtf8(loglib::CanonicalLevelName(*level).data()).toHtmlEscaped();
                }
            }
        }

        if (!anchorTooltip.isEmpty() && !levelTooltip.isEmpty())
        {
            // The note of the anchor comes first, then the level.
            return QStringLiteral("<qt>%1<br/>%2</qt>").arg(anchorTooltip, levelTooltip);
        }
        if (!anchorTooltip.isEmpty())
        {
            return QStringLiteral("<qt>%1</qt>").arg(anchorTooltip);
        }
        if (!levelTooltip.isEmpty())
        {
            return QStringLiteral("<qt>%1</qt>").arg(levelTooltip);
        }
        return {};
    }

    case LogModelItemDataRole::SortRole:
    {
        loglib::LogValue value =
            mLogTable.ValueAt(static_cast<size_t>(index.row()), static_cast<size_t>(index.column()));
        return std::visit(
            [](auto &&arg) -> QVariant {
                using T = std::decay_t<decltype(arg)>;
                if constexpr (std::is_same_v<T, std::string>)
                {
                    return QVariant(ConvertToSingleLineCompactQString(arg));
                }
                else if constexpr (std::is_same_v<T, std::string_view>)
                {
                    // Materialise: view aliases mmap and may outlive it.
                    return QVariant(ConvertToSingleLineCompactQString(std::string(arg)));
                }
                else if constexpr (std::is_same_v<T, int64_t>)
                {
                    return QVariant::fromValue<qlonglong>(arg);
                }
                else if constexpr (std::is_same_v<T, uint64_t>)
                {
                    return QVariant::fromValue<qulonglong>(arg);
                }
                else if constexpr (std::is_same_v<T, double> || std::is_same_v<T, bool>)
                {
                    return {arg};
                }
                else if constexpr (std::is_same_v<T, loglib::TimeStamp>)
                {
                    return QVariant::fromValue<qint64>(arg.time_since_epoch().count());
                }
                else if constexpr (std::is_same_v<T, std::monostate>)
                {
                    return {};
                }
                else
                {
                    static_assert(std::is_same_v<T, void>, "non-exhaustive visitor!");
                }
            },
            value
        );
    }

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

    default:
        return {};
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
            std::vector<AnchorManager::Key> evictedAnchorKeys = CollectAnchorKeysInPrefix(static_cast<int>(dropCount));
            beginRemoveRows(QModelIndex(), 0, static_cast<int>(dropCount) - 1);
            mLogTable.EvictPrefixRows(dropCount);
            endRemoveRows();
            if (!evictedAnchorKeys.empty() && mAnchors != nullptr)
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
    mFirstLevelColumnCache = LEVEL_COLUMN_UNCACHED;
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
    mFirstLevelColumnCache = LEVEL_COLUMN_UNCACHED;
    endMoveColumns();
    return true;
}
