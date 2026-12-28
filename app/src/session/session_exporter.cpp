#include "session/session_exporter.hpp"

#include "models/anchor_manager.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"
#include "settings/remembered_state.hpp"
#include "support/qstring_path.hpp"
#include "support/readable_amount.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/error.hpp>
#include <loglib/output/exports/export_sink.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/output/session_bundle.hpp>

#include <QFileInfo>
#include <QFuture>
#include <QtConcurrent/QtConcurrent>

#include <cstdint>
#include <exception>
#include <stdexcept>
#include <utility>

namespace
{

/** Says how many rows of a live tail were lost during the export. Empty if there were none. */
QString DescribeDroppedRows(const ExportResult &result)
{
    return result.droppedRows == 0 ? QString()
                                   : SessionExporter::tr(
                                         ". %Ln new lines did not fit in the row limit meanwhile.",
                                         nullptr,
                                         static_cast<int>(result.droppedRows)
                                     );
}

} // namespace

SessionExporter::SessionExporter(LogSession &session)
    : QObject(&session), mSession(session)
{
    connect(&mWatcher, &QFutureWatcherBase::finished, this, &SessionExporter::OnWorkerFinished);
}

SessionExporter::~SessionExporter()
{
    DrainWorker();
    if (mPause.has_value())
    {
        // The session is going away, so nobody needs the rows that waited.
        mPause->Abandon();
    }
}

void SessionExporter::ExportRows(loglib::ExportRequest request, const QString &destination, const QString &formatLabel)
{
    if (mRunning)
    {
        return;
    }
    mPause.emplace(mSession);
    mStopSource = loglib::StopSource{};
    request.table = &mSession.Model()->Table();
    request.stopToken = mStopSource.GetToken();
    request.progress = [this](std::uint64_t rowsWritten, std::uint64_t /*total*/) {
        mRowsWritten.storeRelaxed(static_cast<qint64>(rowsWritten));
    };
    const auto rowsTotal = static_cast<qint64>(request.rows.size());
    Start(
        {.destination = destination, .formatLabel = formatLabel, .error = {}},
        rowsTotal,
        [this, rowsTotal, request = std::move(request), path = logapp::QStringToFsPath(destination)] {
            // Without Finish the sink removes the unfinished file, so a failed export leaves nothing behind.
            loglib::FileSink sink(path);
            loglib::ExportRows(request, sink);
            sink.Finish();
            mRowsWritten.storeRelaxed(rowsTotal);
        }
    );
}

void SessionExporter::ExportBundle(const QString &destination, int compressionLevel, int totalWorkers)
{
    if (mRunning)
    {
        return;
    }
    // Before the columns are copied, because the pause can bring the last batch with a new one.
    mPause.emplace(mSession);
    mStopSource = loglib::StopSource{};
    mSession.UpdateView();

    // The worker gets a copy, because the user can still change the view.
    const LogModel &model = *mSession.Model();
    loglib::LogConfiguration configuration;
    configuration.columns = model.Layout().Columns();
    configuration.view = mSession.View();
    // The bundle contains the rows, so it can keep the anchors of a stream too.
    configuration.view.anchors = mSession.Anchors()->EntriesIncludingRuntimeOnly();

    loglib::SessionBundleWriteOptions options;
    options.compressionLevel = compressionLevel;
    options.totalWorkers = totalWorkers;
    options.stopToken = mStopSource.GetToken();
    options.progress = [this](std::uint64_t rowsWritten, std::uint64_t /*total*/) {
        mRowsWritten.storeRelaxed(static_cast<qint64>(rowsWritten));
    };
    Start(
        {.destination = destination, .formatLabel = tr("Session bundle"), .isBundle = true, .error = {}},
        static_cast<qint64>(model.Table().Data().Lines().size()),
        [table = &model.Table(),
         configuration = std::move(configuration),
         options = std::move(options),
         path = logapp::QStringToFsPath(destination)] {
            loglib::WriteSessionBundle(*table, configuration, path, options);
        }
    );
}

void SessionExporter::Start(ExportResult details, qint64 rowsTotal, std::function<void()> work)
{
    mCurrent = std::move(details);
    mRowsTotal = rowsTotal;
    mRowsWritten.storeRelaxed(0);
    mStartedAt = std::chrono::steady_clock::now();
    mRunning = true;
    emit runningChanged();

    // The worker may use this object, because the destructor waits for it.
    // NOLINTNEXTLINE(bugprone-exception-escape): QtConcurrent stores an exception in the future
    mWatcher.setFuture(QtConcurrent::run([work = std::move(work)] -> Outcome {
        try
        {
            work();
            return {};
        }
        catch (const loglib::OperationCancelled &)
        {
            return {.error = {}, .cancelled = true};
        }
        catch (const std::exception &e)
        {
            return {.error = e.what()};
        }
        catch (...)
        {
            return {.error = "unknown error"};
        }
    }));
}

void SessionExporter::OnWorkerFinished()
{
    // Cancel gives the watcher an empty future, which also reports that it finished.
    if (!mRunning)
    {
        return;
    }
    const Outcome outcome = mWatcher.result();
    ExportResult result = std::exchange(mCurrent, {});
    result.cancelled = outcome.cancelled;
    result.rows = RowsWritten();
    result.elapsed = std::chrono::steady_clock::now() - mStartedAt;
    if (!outcome.error.empty())
    {
        const QString text =
            result.isBundle ? tr("Failed to export session bundle '%1': %2") : tr("Failed to export '%1': %2");
        result.error = text.arg(result.destination, QString::fromLocal8Bit(outcome.error));
        mSession.AppLogger().warn(std::runtime_error(result.error.toStdString()), "exporting failed");
    }
    result.droppedRows = mPause.has_value() ? mPause->DroppedRows() : 0;
    mRunning = false;
    ResumeStream();
    emit runningChanged();
    Report(result);
    emit finished(result);
}

void SessionExporter::Report(const ExportResult &result)
{
    const QString name = QFileInfo(result.destination).fileName();
    if (result.cancelled)
    {
        const QString text = result.isBundle ? tr("Session bundle export cancelled: %1") : tr("Export cancelled: %1");
        mSession.ShowStatus(text.arg(name) + DescribeDroppedRows(result));
        return;
    }
    if (!result.error.isEmpty())
    {
        const QString title = result.isBundle ? tr("Session Bundle Export Failed") : tr("Export Failed");
        mSession.ReportErrors(title, MessagesAsParseErrors({result.error.toStdString()}));
        mSession.ShowFailure(title, result.error);
        return;
    }
    const QString elapsed = logapp::ReadableDuration(result.elapsed);
    const QString text =
        result.isBundle
            ? tr("Exported session bundle with %L1 rows to %2 in %3").arg(result.rows).arg(name, elapsed)
            : tr("Exported %L1 rows to %2 (%3) in %4").arg(result.rows).arg(name, result.formatLabel, elapsed);
    mSession.ShowStatus(text + DescribeDroppedRows(result));
    // Only a folder that could be written to is worth offering again.
    remembered::RememberExportFolderOf(result.destination);
}

void SessionExporter::RequestStop() noexcept
{
    mStopSource.RequestStop();
}

void SessionExporter::Cancel()
{
    if (!mRunning)
    {
        return;
    }
    // Ending first makes OnWorkerFinished ignore this worker.
    mRunning = false;
    mCurrent = {};
    DrainWorker();
    ResumeStream();
    emit runningChanged();
}

void SessionExporter::ResumeStream()
{
    mPause.reset();
}

void SessionExporter::DrainWorker()
{
    mStopSource.RequestStop();
    mWatcher.waitForFinished();
    mWatcher.setFuture(QFuture<Outcome>{});
}
