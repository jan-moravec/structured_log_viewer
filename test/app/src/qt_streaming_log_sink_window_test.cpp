#include "apptest_support.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/filter_editor.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/record_details_dock.hpp"
#include "models/highlight_rule_set.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "session/session_loader.hpp"
#include "test_services.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/record_details_widget.hpp"

#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <test_common/wait.hpp>

#include <QAbstractButton>
#include <QAbstractItemDelegate>
#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QDataStream>
#include <QDateEdit>
#include <QDialogButtonBox>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGroupBox>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QLocalSocket>
#include <QLockFile>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRect>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalSpy>
#include <QSortFilterProxyModel>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QString>
#include <QStringList>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimeEdit>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUuid>
#include <QVariant>
#include <QWheelEvent>
#include <QWindow>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>
#include <zlib.h>

using namespace logapp;
using namespace apptest_support;

class QtStreamingLogSinkWindowTest : public apptest_support::AppTestBase
{
    Q_OBJECT

private slots:
    // A parse that throws reports one error and finishes the sink exactly once: the library finishes it when the parse
    // throws, and the worker boundary does not finish it a second time.
    static void TestThrowingParseFinishesSinkOnce()
    {
        LogModel model(Services().theme);
        QSignalSpy finishedSpy(&model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto source = std::make_unique<loglib::StreamLineSource>("<throwing>");
        const loglib::ParserOptions options;
        model.BeginStreaming(std::make_shared<ThrowingBytesProducer>(), std::move(source), options);

        QVERIFY(finishedSpy.wait(60000));
        // Absence: give a second, wrongly sent OnFinished the chance to arrive. Nothing marks the end of that
        // period, so the wait is short and fixed.
        WaitToProveAbsence(std::chrono::milliseconds(100));
        QCOMPARE(finishedSpy.count(), 1);

        const auto &errors = model.StreamingErrors();
        QCOMPARE(static_cast<int>(errors.size()), 1);
        QCOMPARE(
            QString::fromStdString(loglib::FormatParseError(errors.front())),
            QStringLiteral("Streaming parse failed: producer failed")
        );
    }

    // Back-pressure: when the GUI thread cannot keep up, the worker
    // posting batches via `OnBatch` must block on the bounded queue
    // once it fills. This test fills the queue without spinning the
    // event loop, samples that the worker is parked on the (cap+1)-th
    // call, then drains via `processEvents` and confirms every batch
    // eventually lands.
    static void TestBoundedQueueBlocksWorkerWhenGuiFallsBehind()
    {
        constexpr std::size_t CAPACITY = 4;
        constexpr int TOTAL_BATCHES = static_cast<int>(CAPACITY) + 5;
        LogModel model(Services().theme, nullptr, CAPACITY);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);
        QCOMPARE(sink->PendingCapacity(), CAPACITY);

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        std::atomic<int> enqueuedCount{0};
        std::thread worker([&]() {
            for (int i = 0; i < TOTAL_BATCHES; ++i)
            {
                sink->OnBatch(
                    MakeSyntheticBatch(streamSource, valueKey, static_cast<size_t>(i) + 1, 1, /*declareNewKey=*/i == 0)
                );
                enqueuedCount.fetch_add(1, std::memory_order_release);
            }
        });

        // Wait for the worker to fill the queue. We deliberately do
        // NOT spin the event loop here -- the drain lambda must stay
        // queued so the worker has nowhere to push the (cap+1)-th batch.
        QVERIFY(test_common::WaitUntil([&] {
            return enqueuedCount.load(std::memory_order_acquire) >= static_cast<int>(CAPACITY);
        }));
        // Producer must remain parked: count stays at cap for a
        // sustained sample window. Absence of progress has no signal, so
        // time is the only evidence.
        test_common::SleepToProveAbsence(std::chrono::milliseconds(50));
        QCOMPARE(enqueuedCount.load(std::memory_order_acquire), static_cast<int>(CAPACITY));

        // Now spin the event loop so the drain lambda runs, pulls
        // batches out, wakes the worker, and the rest go through.
        QVERIFY(WaitUntilProcessingEvents([&] {
            return enqueuedCount.load(std::memory_order_acquire) >= TOTAL_BATCHES;
        }));
        worker.join();

        // Final drain so any trailing posted lambda runs.
        QCoreApplication::processEvents();
        QCOMPARE(model.rowCount(), TOTAL_BATCHES);

        model.EndStreaming(false);
    }

    // Stop integration: when the worker is parked inside the bounded
    // queue and the GUI calls `Reset`, `RequestStop -> NotifyStop` must
    // wake the worker immediately (no polling). Without the explicit
    // `NotifyStop` hook the worker would deadlock against
    // `mStreamingWatcher->waitForFinished()`.
    static void TestStopWhileWorkerBlockedOnBoundedQueue()
    {
        constexpr std::size_t CAPACITY = 1;
        LogModel model(Services().theme, nullptr, CAPACITY);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        // Pre-fill the queue so the next enqueue blocks.
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 1, /*declareNewKey=*/true));

        std::atomic<bool> entered{false};
        std::atomic<bool> finished{false};
        std::thread worker([&]() {
            entered.store(true, std::memory_order_release);
            sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 2, 1, /*declareNewKey=*/false));
            finished.store(true, std::memory_order_release);
        });

        // Give the worker a moment to actually park inside the queue's
        // condition variable.
        test_common::LetWaiterPark(entered);
        QVERIFY(!finished.load(std::memory_order_acquire));

        // Reset must wake the parked worker via NotifyStop and return
        // well inside this deadline. Without NotifyStop the
        // `waitForFinished` step would still complete (no QFuture is
        // associated with the synthetic worker), but the worker
        // thread's `WaitEnqueue` would never return -- our `worker.join()`
        // below would deadlock.
        const auto resetStart = std::chrono::steady_clock::now();
        model.Reset();
        const auto resetElapsed = std::chrono::steady_clock::now() - resetStart;
        QVERIFY2(
            resetElapsed < std::chrono::seconds(1),
            qPrintable(QStringLiteral("Reset took %1 ms; expected < 1000 ms")
                           .arg(std::chrono::duration_cast<std::chrono::milliseconds>(resetElapsed).count()))
        );

        worker.join();
        QVERIFY(finished.load(std::memory_order_acquire));
    }

    // Throughput / FIFO: drive many small batches through the bounded
    // queue with a small capacity and a draining GUI; every batch must
    // arrive in order. Guards against drain-side dropouts and against
    // the lazy `mDrainScheduled` flag missing a re-arm window.
    static void TestNoBatchLossUnderBackPressure()
    {
        constexpr std::size_t CAPACITY = 8;
        constexpr int TOTAL_BATCHES = 200;
        LogModel model(Services().theme, nullptr, CAPACITY);

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        std::atomic<bool> producerDone{false};
        std::thread worker([&]() {
            for (int i = 0; i < TOTAL_BATCHES; ++i)
            {
                sink->OnBatch(
                    MakeSyntheticBatch(streamSource, valueKey, static_cast<size_t>(i) + 1, 1, /*declareNewKey=*/i == 0)
                );
            }
            producerDone.store(true, std::memory_order_release);
        });

        QVERIFY(WaitUntilProcessingEvents([&] { return model.rowCount() >= TOTAL_BATCHES; }));
        worker.join();
        QVERIFY(producerDone.load(std::memory_order_acquire));

        QCOMPARE(model.rowCount(), TOTAL_BATCHES);
        // FIFO: with newest-first OFF (default) the source-row at
        // position K must be the K-th appended row.
        for (int row = 0; row < TOTAL_BATCHES; ++row)
        {
            const QVariant insertionOrder = model.data(model.index(row, 0), LogModelItemDataRole::InsertionOrderRole);
            QCOMPARE(insertionOrder.toInt(), row);
        }

        model.EndStreaming(false);
    }

    // Regression: `Reset()` must emit a compensating `streamingFinished` based
    // on a GUI-thread flag (`mStreamingActive`), not `isRunning()` — the
    // latter races with the queued `OnFinished` and would silently drop the
    // signal, leaving configuration menus disabled.
    static void TestResetAfterBeginStreamingEmitsCompensatingFinished()
    {
        // Use a tiny in-memory file so BeginStreaming has a valid FileLineSource
        // to install on the model.
        const TempJsonFile fixture(QStringList{QStringLiteral(R"({"a": 1})")});

        LogModel model(Services().theme);
        QSignalSpy finishedSpy(&model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        static_cast<void>(model.BeginStreamingForSyncTest(std::move(fileSource)));

        // No parser is started, so `EndStreaming` will never fire on its own.
        // `Reset()` must emit `streamingFinished(true)` itself based on the
        // GUI-thread flag set by `BeginStreaming`.
        model.Reset();

        QCOMPARE(finishedSpy.count(), 1);
        QCOMPARE(finishedSpy.takeFirst().value(0).value<StreamingResult>(), StreamingResult::Cancelled);

        // A second `Reset()` after the first one already cleared the flag
        // must not emit a spurious `streamingFinished` (otherwise repeated
        // user-driven file opens would emit duplicate signals).
        model.Reset();
        QCOMPARE(finishedSpy.count(), 0);
    }

    // Regression: the sink-generation bump must happen in
    // `DropPendingBatches()` (called *after* `waitForFinished()`), not in
    // `RequestStop()`. Otherwise drain-phase queued lambdas pass the
    // mismatch check and run after `Reset()` has destroyed `mLogTable`
    // (use-after-free on dangling `FileLineSource*` + spurious second `streamingFinished`).
    static void TestResetDuringStreamingDropsDrainPhaseBatch()
    {
        const TempJsonFile fixture(QStringList{QStringLiteral(R"({"a": 1})")});

        LogModel model(Services().theme);
        QSignalSpy finishedSpy(&model, &LogModel::streamingFinished);
        QVERIFY(finishedSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();

        // The parseCallable parks on a CV until the test thread releases it,
        // which happens AFTER the worker has emitted drain-phase
        // `OnBatch` + `OnFinished` (the racy queued lambdas the fix invalidates).
        std::mutex releaseMutex;
        std::condition_variable releaseCv;
        bool released = false;
        QtStreamingLogSink *sinkBeforeBegin = model.Sink();
        QVERIFY(sinkBeforeBegin != nullptr);

        const loglib::StopToken stop = model.BeginStreaming(
            std::move(fileSource),
            [sinkBeforeBegin, sourcePtr, &releaseMutex, &releaseCv, &released](const loglib::StopToken &stopToken) {
                while (!stopToken.StopRequested())
                {
                    std::this_thread::yield();
                }

                loglib::KeyIndex &keys = sinkBeforeBegin->Keys();
                const loglib::KeyId keyId = keys.GetOrInsert("a");
                std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
                values.emplace_back(keyId, loglib::LogValue(int64_t{1}));
                loglib::LogLine line(std::move(values), *sourcePtr, 1);
                loglib::RowBatch batch;
                batch.lines.push_back(std::move(line));
                batch.firstLineNumber = 1;
                sinkBeforeBegin->OnBatch(std::move(batch));
                sinkBeforeBegin->OnFinished(true);

                std::unique_lock lock(releaseMutex);
                releaseCv.wait(lock, [&]() { return released; });
            }
        );
        static_cast<void>(stop);

        // `Reset()` blocks on `waitForFinished()`; release the worker from a
        // separate thread so `Reset()` can return.
        std::thread releaser([&]() {
            // Lets `Reset()` block on the worker first, so the test covers the blocked path. It passes when the
            // release comes before `Reset()` blocks, so this only picks the path under test and is not a
            // correctness wait; nothing observable shows that `Reset()` is blocked.
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            {
                const std::scoped_lock lock(releaseMutex);
                released = true;
            }
            releaseCv.notify_all();
        });

        model.Reset();
        releaser.join();

        // Drain the queued lambdas; with the fix both observe a stale
        // generation and short-circuit.
        QCoreApplication::processEvents();

        QCOMPARE(finishedSpy.count(), 1);
        QCOMPARE(finishedSpy.takeFirst().value(0).value<StreamingResult>(), StreamingResult::Cancelled);
        QCOMPARE(model.rowCount(), 0);
    }

    // Two readers hold the rows, and the user pauses meanwhile. The rows change only when nobody needs them any more.
    static void TestHoldKeepsTheRowsUntilTheLastRelease()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &source = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *const sink = model.Sink();
        const loglib::KeyId key = sink->Keys().GetOrInsert("value");

        // This batch still waits in the queue, so it belongs to the rows that are held.
        sink->OnBatch(MakeSyntheticBatch(source, key, 1, 2, true));
        QCOMPARE(model.rowCount(), 0);
        const std::uint64_t first = sink->Hold();
        QCOMPARE(model.rowCount(), 2);
        QVERIFY(sink->IsPaused());
        QVERIFY(!sink->IsPausedByUser());
        const std::uint64_t second = sink->Hold();

        sink->OnBatch(MakeSyntheticBatch(source, key, 3, 3, false));
        sink->Pause();
        sink->Resume();
        sink->Release(first);
        QCoreApplication::processEvents();
        QCOMPARE(model.rowCount(), 2);
        QVERIFY(sink->IsHeldBy(second));

        sink->Pause();
        sink->Release(second);
        QVERIFY(!sink->IsHeld());
        QVERIFY(sink->IsPaused());
        QCOMPARE(model.rowCount(), 2);
        sink->Resume();
        QVERIFY(!sink->IsPaused());
        QCOMPARE(model.rowCount(), 5);
        QCOMPARE(model.Table().Data().Lines().back().LineId(), size_t{5});

        // A release that comes too late does nothing.
        sink->Release(second);
        QVERIFY(!sink->IsHeld());
        model.EndStreaming(false);
    }

    // The parse can end while an export reads the rows. The model hears of it only afterwards, and gets all rows.
    static void TestEndOfTheStreamWaitsForTheRelease()
    {
        LogModel model(Services().theme);
        const QSignalSpy finished(&model, &LogModel::streamingFinished);
        loglib::StreamLineSource &source = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *const sink = model.Sink();
        const loglib::KeyId key = sink->Keys().GetOrInsert("value");

        const std::uint64_t hold = sink->Hold();
        sink->OnBatch(MakeSyntheticBatch(source, key, 1, 4, true));
        sink->OnFinished(false);
        QCoreApplication::processEvents();
        QCOMPARE(finished.count(), 0);
        QCOMPARE(model.rowCount(), 0);
        QVERIFY(model.IsStreamingActive());

        sink->Release(hold);
        QCOMPARE(model.rowCount(), 4);
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(!model.IsStreamingActive());
    }

    // Nobody can press Resume after the end, so the rows of the pause must not be lost.
    static void TestEndOfAPausedStreamShowsItsRows()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &source = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *const sink = model.Sink();
        const loglib::KeyId key = sink->Keys().GetOrInsert("value");

        sink->Pause();
        sink->OnBatch(MakeSyntheticBatch(source, key, 1, 4, true));
        sink->OnFinished(false);
        QTRY_VERIFY(!model.IsStreamingActive());
        QCOMPARE(model.rowCount(), 4);
        QVERIFY(!sink->IsPaused());
    }

    // A parser announces a new key once. The column has to come even if the row limit drops the row that had the key.
    static void TestDroppedRowsStillBringTheirColumns()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &source = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *const sink = model.Sink();
        const loglib::KeyId key = sink->Keys().GetOrInsert("value");

        sink->Pause();
        sink->OnBatch(MakeSyntheticBatch(source, key, 1, 4, true));
        sink->OnBatch(MakeSyntheticBatch(source, key, 5, 4, false));
        sink->TrimPausedBufferTo(3);
        QCOMPARE(sink->PausedLineCount(), size_t{3});
        sink->Resume();
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(model.columnCount(), 1);

        sink->Pause();
        sink->TrimPausedBufferTo(0);
        sink->Resume();
        QCOMPARE(model.rowCount(), 3);
        model.EndStreaming(false);
    }

    static void TestAPauseThatDropsEveryRowStillBringsTheColumns()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &source = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *const sink = model.Sink();
        const loglib::KeyId key = sink->Keys().GetOrInsert("value");

        sink->Pause();
        sink->OnBatch(MakeSyntheticBatch(source, key, 1, 4, true));
        sink->TrimPausedBufferTo(0);
        QCOMPARE(sink->PausedLineCount(), size_t{0});
        sink->Resume();
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(model.columnCount(), 1);

        sink->OnBatch(MakeSyntheticBatch(source, key, 5, 2, false));
        QTRY_COMPARE(model.rowCount(), 2);
        model.EndStreaming(false);
    }

    // Sink Pause/Resume: while paused, `OnBatch` redirects into the paused
    // buffer instead of posting per-batch QueuedConnection lambdas; on
    // Resume the buffer is coalesced into a single batch and posted to
    // `LogModel::AppendBatch`.
    static void TestSinkPauseResumeCoalescesBufferedBatches()
    {
        LogModel model(Services().theme);
        const QSignalSpy lineCountSpy(&model, &LogModel::lineCountChanged);
        QVERIFY(lineCountSpy.isValid());

        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);
        QVERIFY(sink->IsActive());

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->Pause();
        QVERIFY(sink->IsPaused());

        // Push three batches into the sink while paused — they must NOT
        // reach the model (no `lineCountChanged` ticks observed).
        const int batchesWhilePaused = 3;
        const int linesPerBatch = 5;
        for (int b = 0; b < batchesWhilePaused; ++b)
        {
            const auto firstLineId = (static_cast<size_t>(b) * static_cast<size_t>(linesPerBatch)) + size_t{1};
            const bool declareNewKey = (b == 0);
            // Direct call to OnBatch from this thread mirrors the worker.
            sink->OnBatch(MakeSyntheticBatch(
                streamSource, valueKey, firstLineId, static_cast<size_t>(linesPerBatch), declareNewKey
            ));
        }

        // Drain the event loop just to be sure no QueuedConnection lambdas
        // slipped through.
        QCoreApplication::processEvents();
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), batchesWhilePaused * linesPerBatch);

        // Resume coalesces the three batches into a single batch and posts
        // it via QueuedConnection; `processEvents` runs the lambda.
        sink->Resume();
        QVERIFY(!sink->IsPaused());
        QCoreApplication::processEvents();

        QCOMPARE(model.rowCount(), batchesWhilePaused * linesPerBatch);
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), 0);

        model.EndStreaming(false);
    }

    // A later batch can list more converted time keys than the first one, when a time field starts later in the file.
    // The merged batch must list them too. Otherwise the table converts the column again, over all rows, which shows
    // here because the text of the row is one that the parser is said to have left as it is.
    static void TestMergedBatchesListTheTimeKeysOfLaterBatches()
    {
        LogModel model(Services().theme);
        model.SetTimeZone(TestTimeZone());
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);
        const loglib::KeyId valueKey = sink->Keys().GetOrInsert("value");
        const loglib::KeyId timeKey = sink->Keys().GetOrInsert("timestamp");

        sink->Pause();
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 1, true));

        loglib::RowBatch withTime;
        withTime.firstLineNumber = 2;
        withTime.newKeys.emplace_back("timestamp");
        withTime.convertedTimeKeys = {timeKey};
        const size_t lineId = streamSource.AppendLine("synthetic line 2", std::string{});
        std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
        values.emplace_back(timeKey, loglib::LogValue(std::string("2026-01-01T10:00:00Z")));
        withTime.lines.emplace_back(std::move(values), streamSource, lineId);
        sink->OnBatch(std::move(withTime));
        sink->Resume();
        QCoreApplication::processEvents();

        QCOMPARE(model.rowCount(), 2);
        const auto &columns = model.Table().Layout().Columns();
        const auto column = std::ranges::find(columns, std::string("timestamp"), &loglib::Column::header);
        QVERIFY(column != columns.end());
        QVERIFY(column->type == loglib::ColumnType::Time);
        const auto columnIndex = static_cast<size_t>(std::distance(columns.begin(), column));
        QVERIFY(!std::holds_alternative<loglib::TimeStamp>(model.Table().ValueAt(1, columnIndex)));

        model.EndStreaming(false);
    }

    // Regression: pausing a *static-streaming* session (the **Stream** menu
    // is reachable from both paths because `TogglePauseStream` only gates
    // on `IsStreamingActive()`) must not silently drop the buffered rows
    // on Resume. The bug was `CoalesceLocked` only moving `streamLines` /
    // `errors` / `newKeys`, dropping the `lines` and `localLineOffsets`
    // payload that the static path emits, and `PausedLineCountLocked`
    // only summing `streamLines.size()` (so the status-bar `K buffered`
    // would read 0 even with rows queued).
    static void TestSinkPauseResumePreservesStaticLineBatches()
    {
        // Need a real file because the `FileLineSource` (and the
        // model's `LogTable::AppendBatch` path that consumes `lines`) hold
        // pointers into the file. The file's contents don't have to match
        // what we synthesise -- we never call `LogLine::Value()` on them
        // through the table -- but they must outlive the test.
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"a": 1})"),
                QStringLiteral(R"({"a": 2})"),
                QStringLiteral(R"({"a": 3})"),
            }
        );

        LogModel model(Services().theme);
        const QSignalSpy lineCountSpy(&model, &LogModel::lineCountChanged);
        QVERIFY(lineCountSpy.isValid());

        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        static_cast<void>(model.BeginStreamingForSyncTest(std::move(fileSource)));

        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);
        QVERIFY(sink->IsActive());

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId keyId = keys.GetOrInsert(std::string("a"));

        sink->Pause();
        QVERIFY(sink->IsPaused());

        // Push three static-path batches (`lines` + paired
        // `localLineOffsets`) into the sink while paused.
        const int batchesWhilePaused = 3;
        const int linesPerBatch = 4;
        size_t cursorOffset = 0;
        for (int b = 0; b < batchesWhilePaused; ++b)
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = (static_cast<size_t>(b) * static_cast<size_t>(linesPerBatch)) + size_t{1};
            batch.lines.reserve(linesPerBatch);
            batch.localLineOffsets.reserve(linesPerBatch);
            for (int i = 0; i < linesPerBatch; ++i)
            {
                const auto lineNumber =
                    (static_cast<size_t>(b) * static_cast<size_t>(linesPerBatch)) + static_cast<size_t>(i) + size_t{1};
                std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
                values.emplace_back(keyId, loglib::LogValue(static_cast<int64_t>(lineNumber)));
                batch.lines.emplace_back(std::move(values), *sourcePtr, lineNumber);
                cursorOffset += 16;
                batch.localLineOffsets.push_back(static_cast<uint64_t>(cursorOffset));
            }
            sink->OnBatch(std::move(batch));
        }

        QCoreApplication::processEvents();
        // No queued lambdas fired (we're paused); the buffered
        // count reflects the `lines` payload.
        QCOMPARE(model.rowCount(), 0);
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), batchesWhilePaused * linesPerBatch);

        // Resume coalesces all three batches and posts once.
        sink->Resume();
        QVERIFY(!sink->IsPaused());
        QCoreApplication::processEvents();

        QCOMPARE(model.rowCount(), batchesWhilePaused * linesPerBatch);
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), 0);

        model.EndStreaming(false);
    }

    // Pause + cap-shrink interaction: while paused, lowering
    // the retention cap must trim the paused buffer to `cap - visible`
    // (preserving the visible rows). Verified via PausedLineCount().
    static void TestPauseCapShrinkTrimsPausedBuffer()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        model.SetRetentionCap(1000);
        model.AppendBatch(MakeSyntheticBatch(streamSource, valueKey, 1, 100, /*declareNewKey=*/true));
        QCOMPARE(model.rowCount(), 100);

        sink->Pause();
        // 500 paused-buffer rows arrive while paused (visible stays at 100).
        sink->OnBatch(MakeSyntheticBatch(streamSource, valueKey, 101, 500, /*declareNewKey=*/false));
        QCOMPARE(model.rowCount(), 100);
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), 500);

        // Lower cap to (visible + 100). Visible rows must stay; paused buffer
        // must trim down to 100 so visible+buffered <= cap.
        model.SetRetentionCap(100 + 100);
        QCOMPARE(model.rowCount(), 100);
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), 100);

        // Resume drains the trimmed buffer, FIFO-evicting the oldest visible
        // rows so the post-Resume visible count stays within the cap.
        sink->Resume();
        QCoreApplication::processEvents();
        QCOMPARE(model.rowCount(), 200);

        model.EndStreaming(false);
    }

    //  regression: when the paused-buffer cap forces the
    // sink to drop its oldest entries, the count of lost lines must be
    // observable so the user knows rows were silently discarded during
    // the pause. This test pauses, feeds enough live-tail batches to
    // overflow the cap, and asserts both that `PausedDropCount()` > 0
    // and that the visible+buffered total stayed within the cap.
    static void TestPausedDropCountIsObservable()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);

        const size_t cap = 100;
        model.SetRetentionCap(cap);

        QCOMPARE(static_cast<qulonglong>(sink->PausedDropCount()), qulonglong(0));

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->Pause();
        QVERIFY(sink->IsPaused());

        // Push three 100-line batches while paused. The second and
        // third will each tip the buffer over the cap, evicting the
        // oldest 100 lines per batch. After the third batch the paused
        // buffer holds the most-recent 100 lines and the counter should
        // reflect ~200 evictions.
        const size_t batchLines = 100;
        const int batchesPushed = 3;
        for (int b = 0; b < batchesPushed; ++b)
        {
            const bool firstBatch = (b == 0);
            sink->OnBatch(MakeSyntheticBatch(
                streamSource, valueKey, (static_cast<size_t>(b) * batchLines) + 1, batchLines, firstBatch
            ));
        }

        QCOMPARE(static_cast<int>(sink->PausedLineCount()), static_cast<int>(cap));
        // Each overflow batch evicted 100 lines; two of three batches
        // overflowed → at least 200 lines dropped. (Exactly 200 in
        // practice; assert >= to avoid pinning the exact count against
        // future eviction-policy tweaks.)
        QVERIFY2(
            sink->PausedDropCount() >= batchLines * (batchesPushed - 1),
            qPrintable(QStringLiteral("PausedDropCount=%1 must be >= %2")
                           .arg(static_cast<qulonglong>(sink->PausedDropCount()))
                           .arg(static_cast<qulonglong>(batchLines * (batchesPushed - 1))))
        );

        // Resume and Detach: the counter survives Resume (it's a
        // session-scoped history of drops). Only `Arm()` /
        // `DropPendingBatches()` reset it.
        const uint64_t droppedBeforeResume = sink->PausedDropCount();
        sink->Resume();
        QCoreApplication::processEvents();
        QCOMPARE(sink->PausedDropCount(), droppedBeforeResume);

        model.StopAndKeepRows();
        QCoreApplication::processEvents();
    }

    // Regression: pausing during a live-tail session, feeding N
    // synthetic batches into the paused buffer, then `StopAndKeepRows`
    // must flush every still-buffered row into the visible model so
    // the user sees the final state of the parse rather than losing
    // the last-emitted rows. Asserts that
    // `visibleRows == sumOfBatchedRows - PausedDropCount` so the
    // accounting closes: any row that left the paused buffer either
    // landed in the visible model or was counted in the cap-eviction
    // counter, but never silently disappeared. Counterpart to
    // `testPausedDropCountIsObservable` (which exercises overflow);
    // this one exercises the under-cap normal-stop path.
    static void TestStopAfterPauseFlushesPausedBufferToModel()
    {
        LogModel model(Services().theme);
        loglib::StreamLineSource &streamSource = BeginSyntheticStreamSession(model);
        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);

        // Cap chosen high enough to never trigger paused-buffer
        // eviction so this test exercises the no-loss path. Five
        // batches of 50 lines = 250 rows, well under cap.
        const size_t cap = 1000;
        model.SetRetentionCap(cap);
        QCOMPARE(static_cast<qulonglong>(sink->PausedDropCount()), qulonglong(0));

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->Pause();
        QVERIFY(sink->IsPaused());

        const size_t batchLines = 50;
        const int batchesPushed = 5;
        const size_t totalLines = batchLines * batchesPushed;
        for (int b = 0; b < batchesPushed; ++b)
        {
            const bool firstBatch = (b == 0);
            sink->OnBatch(MakeSyntheticBatch(
                streamSource, valueKey, (static_cast<size_t>(b) * batchLines) + 1, batchLines, firstBatch
            ));
        }

        QCOMPARE(static_cast<int>(sink->PausedLineCount()), static_cast<int>(totalLines));
        QCOMPARE(model.rowCount(), 0); // still paused, nothing visible

        // StopAndKeepRows must drain the paused buffer into the
        // visible model BEFORE bumping the generation that would
        // short-circuit drain-phase callbacks. The teardown sequence
        // (TeardownStreamingSessionInternal) is responsible for
        // calling `TakePausedBuffer` and feeding it through
        // `AppendBatch` -- this test fails loudly if that step is
        // ever removed.
        model.StopAndKeepRows();
        QCoreApplication::processEvents();

        const qsizetype visible = model.rowCount();
        const auto dropped = static_cast<qulonglong>(sink->PausedDropCount());
        QVERIFY2(
            static_cast<qulonglong>(visible) + dropped == totalLines,
            qPrintable(QStringLiteral("rows accounting failed: visible=%1 + dropped=%2 != totalLines=%3")
                           .arg(visible)
                           .arg(dropped)
                           .arg(static_cast<qulonglong>(totalLines)))
        );
        QCOMPARE(static_cast<int>(visible), static_cast<int>(totalLines));
    }

    // Regression for the `linesDropped` snapshot bug.
    // When the head of `mPausedBatches` is a *static-content* batch
    // (`lines` + `localLineOffsets`, reachable when **Pause** is invoked
    // during a static-streaming parse from the **Stream** menu), the
    // eviction loop in `OnBatch` evicts the whole batch atomically even
    // when its row count exceeds the requested `toDrop` — the
    // `localLineOffsets` may be longer than `lines`, so a partial
    // prefix trim would break `LogTable::AppendBatch`. The counter
    // accumulates the actual lines evicted as the loop runs (not a
    // pre-loop snapshot).
    static void TestPausedDropCountReflectsStaticBatchOverEviction()
    {
        const TempJsonFile fixture(
            QStringList{
                QStringLiteral(R"({"a": 1})"),
                QStringLiteral(R"({"a": 2})"),
                QStringLiteral(R"({"a": 3})"),
            }
        );

        LogModel model(Services().theme);
        auto fileSource = std::make_unique<loglib::FileLineSource>(fixture.Path().toStdString());
        loglib::FileLineSource *sourcePtr = fileSource.get();
        static_cast<void>(model.BeginStreamingForSyncTest(std::move(fileSource)));

        QtStreamingLogSink *sink = model.Sink();
        QVERIFY(sink != nullptr);

        const size_t cap = 100;
        model.SetRetentionCap(cap);
        QCOMPARE(static_cast<qulonglong>(sink->PausedDropCount()), qulonglong(0));

        loglib::KeyIndex &keys = sink->Keys();
        const loglib::KeyId valueKey = keys.GetOrInsert(std::string("value"));

        sink->Pause();
        QVERIFY(sink->IsPaused());

        // Step 1 — fill the paused buffer to the cap with a single
        // *static-content* batch (`lines` + `localLineOffsets`).
        const size_t staticBatchRows = cap; // 100
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = 1;
            batch.newKeys.emplace_back("value");
            batch.lines.reserve(staticBatchRows);
            batch.localLineOffsets.reserve(staticBatchRows);
            for (size_t i = 0; i < staticBatchRows; ++i)
            {
                const size_t lineNumber = i + 1;
                std::vector<std::pair<loglib::KeyId, loglib::LogValue>> values;
                values.emplace_back(valueKey, loglib::LogValue{static_cast<int64_t>(lineNumber)});
                batch.lines.emplace_back(std::move(values), *sourcePtr, lineNumber);
                batch.localLineOffsets.push_back(lineNumber * 16);
            }
            sink->OnBatch(std::move(batch));
        }
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), static_cast<int>(staticBatchRows));
        QCOMPARE(static_cast<qulonglong>(sink->PausedDropCount()), qulonglong(0));

        // Step 2: push a small live-tail batch that overflows the
        // cap by a fraction of the static head. The entire 100-row
        // static head is evicted atomically; the counter must
        // reflect the actual eviction count. Build the live-tail
        // rows as
        // `LogLine`s referencing a `StreamLineSource` we
        // wire up directly (not via the model — the model is mid-static-
        // session here).
        const size_t overflowRows = 30;
        loglib::StreamLineSource liveTailSource(std::filesystem::path("synthetic"));
        {
            loglib::RowBatch batch;
            batch.firstLineNumber = staticBatchRows + 1;
            batch.lines.reserve(overflowRows);
            for (size_t i = 0; i < overflowRows; ++i)
            {
                const size_t lineId = staticBatchRows + 1 + i;
                static_cast<void>(liveTailSource.AppendLine("synthetic", std::string{}));
                std::vector<loglib::CompactLogValue> compactValues;
                compactValues.push_back(
                    loglib::CompactLogValue::MakeInt64(static_cast<int64_t>(lineId)).WithKey(valueKey)
                );
                batch.lines.emplace_back(std::move(compactValues), liveTailSource, lineId);
            }
            sink->OnBatch(std::move(batch));
        }

        // Whole 100-row static head was evicted; only the 30-row
        // live-tail batch survives. Counter reports the 100 lines
        // that actually left the buffer.
        QCOMPARE(static_cast<int>(sink->PausedLineCount()), static_cast<int>(overflowRows));
        QCOMPARE(static_cast<qulonglong>(sink->PausedDropCount()), static_cast<qulonglong>(staticBatchRows));

        sink->Resume();
        QCoreApplication::processEvents();
        model.StopAndKeepRows();
        QCoreApplication::processEvents();
    }
};

QTEST_MAIN(QtStreamingLogSinkWindowTest)
#include "qt_streaming_log_sink_window_test.moc"
