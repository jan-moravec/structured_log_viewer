/**
 * @brief Writes the rows of a session to a file without blocking the program.
 *
 * SessionExporter belongs to a LogSession. It runs one export at a time on a worker thread, either of chosen rows in
 * one of the export formats or of the whole session as a session bundle. The window asks for the destination, shows the
 * progress and reports the result.
 */
#pragma once

#include "session/stream_pause_scope.hpp"

#include <loglib/core/stop_token.hpp>

#include <QAtomicInteger>
#include <QFutureWatcher>
#include <QObject>
#include <QString>
#include <QtGlobal>

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace loglib
{
struct ExportRequest;
}

namespace logapp
{

class LogSession;

/** @brief How an export ended. */
struct ExportResult
{
    /** @brief The path of the exported file. */
    QString destination;
    /** @brief The name of the format for the user. */
    QString formatLabel;
    /** @brief Whether a session bundle was exported, which has its own messages. */
    bool isBundle = false;
    /** @brief Whether the user stopped the export. The file was not written then. */
    bool cancelled = false;
    /** @brief Why the export failed. Empty if it did not. */
    QString error;
    /** @brief How many rows were written. */
    qint64 rows = 0;
    /** @brief How long the export took. */
    std::chrono::steady_clock::duration elapsed{};
    /** @brief How many new rows of a live tail were lost, because more of them arrived than the row limit allows. */
    std::uint64_t droppedRows = 0;
};

/**
 * @brief Runs the exports of one session.
 *
 * The worker reads the rows directly from the model and takes no lock. So nothing may change the rows while an export
 * runs. A live tail is paused until the worker has ended. New rows then wait in the buffer of QtStreamingLogSink, and
 * only the GUI thread adds rows to the table. The text of the lines and the names of the keys may be read while the
 * parser goes on. SessionLoader cancels the export before it opens anything, and so does LogSession before it stops the
 * stream.
 */
class SessionExporter : public QObject
{
    Q_OBJECT

public:
    /** @brief Creates the exporter of a session, which also becomes its parent. */
    explicit SessionExporter(LogSession &session);
    /** @brief Stops a running export and waits for it. */
    ~SessionExporter() override;

    SessionExporter(const SessionExporter &) = delete;
    SessionExporter &operator=(const SessionExporter &) = delete;
    SessionExporter(SessionExporter &&) = delete;
    SessionExporter &operator=(SessionExporter &&) = delete;

    /**
     * @brief Starts to export rows. Does nothing while another export runs.
     *
     * For a live tail, choose the rows within a StreamPauseScope, and end it only after this call. Otherwise the rows
     * could be others when the export starts.
     *
     * @param request The rows, the columns and the format. The table of this session is filled in here.
     * @param formatLabel The name of the format for the user.
     */
    void ExportRows(loglib::ExportRequest request, const QString &destination, const QString &formatLabel);

    /** @brief Starts to export all rows with the view of the session. Does nothing while another export runs. */
    void ExportBundle(const QString &destination, int compressionLevel, int totalWorkers);

    [[nodiscard]] bool IsRunning() const noexcept
    {
        return mRunning;
    }

    /** @brief Asks the export to stop and returns at once. It then finishes as cancelled. */
    void RequestStop() noexcept;

    /** @brief Stops the export and waits for the worker. It does not report a result then. */
    void Cancel();

    /** @brief The path of the file that is being written. */
    [[nodiscard]] const QString &Destination() const noexcept
    {
        return mCurrent.destination;
    }

    [[nodiscard]] qint64 RowsWritten() const noexcept
    {
        return mRowsWritten.loadRelaxed();
    }

    /** @brief How many rows the export has to write. */
    [[nodiscard]] qint64 RowsTotal() const noexcept
    {
        return mRowsTotal;
    }

signals:
    /** @brief An export started or ended. */
    void runningChanged();

    /** @brief An export ended on its own or after RequestStop. Emitted after runningChanged. */
    void finished(const ExportResult &result);

private:
    /** @brief What the worker returns. It catches its own exceptions, because a future would lose their message. */
    struct Outcome
    {
        std::string error;
        bool cancelled = false;
    };

    /** @brief Runs the work on a worker thread. */
    void Start(ExportResult details, qint64 rowsTotal, std::function<void()> work);

    /** @brief Reports the result of the worker. */
    void OnWorkerFinished();

    /** @brief Lets a live tail go on, after the worker has ended. */
    void ResumeStream();

    /** @brief Stops the worker, waits for it and forgets its result. */
    void DrainWorker();

    /** @brief Tells the user through the session how an export ended. */
    void Report(const ExportResult &result);

    LogSession &mSession;

    bool mRunning = false;
    /** @brief Exists while an export runs. */
    std::optional<StreamPauseScope> mPause;
    ExportResult mCurrent;
    qint64 mRowsTotal = 0;
    std::chrono::steady_clock::time_point mStartedAt;

    loglib::StopSource mStopSource;
    // The worker writes it, and the window reads it from time to time.
    QAtomicInteger<qint64> mRowsWritten = 0;
    QFutureWatcher<Outcome> mWatcher;
};

} // namespace logapp
