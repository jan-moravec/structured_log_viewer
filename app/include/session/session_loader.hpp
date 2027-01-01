/**
 * @brief Brings rows into a session, from files and from live streams.
 *
 * SessionLoader belongs to a LogSession and is the only place that opens a source for it, so it owns the SessionSource
 * that says what is open. It keeps the files that still wait, unpacks and parses one after another, follows a live file
 * after its rotated files, and settles the session at the end. So a tab in the background loads the same way as the
 * selected one. It also keeps what went wrong, and the offer to read several logs in tabs of their own.
 *
 * It asks no questions and shows nothing. The window first asks about unsaved changes, and it learns what happens from
 * the signals here and in LogSession.
 */
#pragma once

#include "session/live_stream.hpp"
#include "session/open_failure.hpp"
#include "session/session_source.hpp"
#include "session/session_store.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/input/decompressed_file.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/parse/parser_options.hpp>

#include <QAtomicInteger>
#include <QFutureWatcher>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <chrono>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace logapp
{

enum class StreamingResult;
class LogModel;
class LogSession;

/**
 * @brief Loads the sources of one session.
 *
 * Files are opened on a worker thread, and LogModel parses them on another one. Every function here returns at once,
 * except that replacing a source waits until its workers have stopped.
 */
class SessionLoader : public QObject
{
    Q_OBJECT

public:
    /** @brief Whether to open the rotated files next to a log too. */
    enum class RotatedHistory
    {
        /** @brief Yes, unless the preference or the session itself turned it off. */
        Add,
        /** @brief Not this time, for example because the files already include them. */
        Leave,
        /**
         * @brief Not for these files, because the request that names them says so. The session remembers that, so they
         * are not looked for later either.
         */
        Off,
    };

    /** @brief Whether a saved network stream starts at once. */
    enum class Listening
    {
        /** @brief Yes, unless the source says that the user has to agree first. */
        Start,
        /** @brief The user has to start it. */
        Wait,
    };

    /** @brief Creates the loader of a session, which also becomes its parent. The models must exist already. */
    explicit SessionLoader(LogSession &session);
    /** @brief Stops the worker that opens a file and waits for it. */
    ~SessionLoader() override;

    SessionLoader(const SessionLoader &) = delete;
    SessionLoader &operator=(const SessionLoader &) = delete;
    SessionLoader(SessionLoader &&) = delete;
    SessionLoader &operator=(SessionLoader &&) = delete;

    /** @brief What this session has open, and in which state. */
    [[nodiscard]] const SessionSource &Source() const noexcept
    {
        return *mSource;
    }

    /** @brief The source with the files that are not loaded yet. It is empty if there is none. */
    [[nodiscard]] loglib::SourceDescriptor SourceWithWaitingFiles() const;

    /** @brief Whether the preference allows to look for rotated files, and the source of this session does too. */
    [[nodiscard]] bool FollowsRotatedFiles() const;

    /** @brief The sources that could not be opened, until the user has read about them. */
    [[nodiscard]] const std::vector<OpenFailure> &OpenFailures() const noexcept
    {
        return mOpenFailures;
    }

    /** @brief Adds failures and emits openFailuresChanged once, because a screen reader speaks each change. */
    void AddOpenFailures(std::vector<OpenFailure> failures);

    /** @brief Forgets the failures, because something else is opened, the tab is cleared or the user read them. */
    void ClearOpenFailures();

    /** @brief Why the program could not listen on the address of this session. Empty if it did not try or could. */
    [[nodiscard]] const QString &ListenError() const noexcept
    {
        return mListenError;
    }

    /**
     * @brief The files of each log that was opened into this one table, if the user can still open them in separate
     * tabs instead. Otherwise empty.
     */
    [[nodiscard]] const std::vector<QStringList> &MergedLogs() const noexcept
    {
        return mMergedLogs;
    }

    /** @brief Offers to open these logs in separate tabs. */
    void SetMergedLogs(std::vector<QStringList> logs);

    /** @brief Ends the offer, because the user turned it down or started to work with the table. */
    void DismissMergedLogs();

    /**
     * @brief Stops everything that runs in this session and removes its rows, with all that describes them.
     *
     * The columns and the sort stay, so that the next source is shown the same way. LogSession::Clear removes them too.
     */
    void ResetForNewSource();

    /**
     * @brief Adds files to those that are open. They wait if others are still loading.
     *
     * A single session bundle opened into an empty session brings its own columns and view. A live stream has only one
     * source, so do not call it while one runs.
     */
    void OpenFiles(const QStringList &files, RotatedHistory history = RotatedHistory::Add);

    /** @brief Opens files in place of everything that is open. */
    void ReplaceWithFiles(const QStringList &files, RotatedHistory history = RotatedHistory::Add);

    /** @brief Replaces everything that is open with a configuration, and opens the given files with it. */
    void ReplaceWithFiles(
        loglib::LogConfiguration configuration,
        const QString &path,
        const QStringList &files,
        RotatedHistory history = RotatedHistory::Add
    );

    /**
     * @brief Replaces everything that is open with a saved session, and opens its source the same way as before.
     *
     * Files are read again. A followed file is read as it is now and followed, together with its rotated files, which
     * are looked up again if the session allows it. A network stream listens on its address again. Its rows are not
     * saved, and neither are those of standard input, which cannot be opened again.
     *
     * If the source cannot be opened, the error is reported, and the session keeps its view and its source. Saving it
     * and opening it later then tries again.
     *
     * @param path The file of the session that the user opened, for messages. Empty for a session from the store.
     * @param saved The handle from the SessionStore, so that the session is saved under its id again. Empty if the
     * session is not from the store, or if another tab has it.
     */
    void OpenSession(
        loglib::LogConfiguration configuration,
        const QString &path,
        SavedSession saved = {},
        Listening listening = Listening::Start,
        RotatedHistory history = RotatedHistory::Add
    );

    /**
     * @brief Applies a configuration to the rows that are open.
     *
     * With rows, the columns are merged as MergeColumns says, so no column of the log goes away.
     * Only an empty session takes over the source that the configuration names, without opening it.
     *
     * @param path Where the configuration is saved, for messages.
     */
    void ApplyConfiguration(loglib::LogConfiguration configuration, const QString &path);

    /**
     * @brief Follows a file in place of everything that is open. A session without a log keeps its view.
     *
     * Its rotated files are loaded first. If the given file is itself a rotated one, the current file of its log is
     * followed.
     */
    void OpenLiveTail(const QString &file, RotatedHistory history = RotatedHistory::Add);

    /** @brief Shows an opened stream in place of everything that is open. A session without a log keeps its view. */
    void OpenLiveStream(LiveStream stream);

    /**
     * @brief Listens on an address in place of the network stream of this session.
     *
     * The columns, the filters, the sort and the highlight rules stay, and the rows are removed. The old listener stops
     * first, so the new one can use the same port. If listening fails, the error is reported, and the session keeps the
     * new address, so that the user can correct it or try again.
     *
     * @return Whether the session listens now.
     */
    bool Listen(const NetworkStreamConfig &config);

    /** @brief Listens on the address of this session again. Returns whether that worked, as Listen does. */
    bool StartListening();

    /** @brief The file that is followed as soon as its rotated files are loaded. Otherwise empty. */
    [[nodiscard]] const QString &FileToFollow() const noexcept
    {
        return mFileToFollow;
    }

    /** @brief The files that would be open without the rotated ones that were added. Empty if none were added. */
    [[nodiscard]] const QStringList &FilesBeforeRotation() const noexcept
    {
        return mFilesBeforeRotation;
    }

    /**
     * @brief Whether undoing the rotated files leads back to a live tail instead of files.
     *
     * False once other files were added to the live tail, because it can follow only one file.
     */
    [[nodiscard]] bool WasLiveTailBeforeRotation() const noexcept
    {
        return mWasLiveTailBeforeRotation;
    }

    /**
     * @brief Turns looking for rotated files on or off for the source of this session, because the user chose it now.
     *
     * The session follows the preference on its own. This also ends what a request to open files said.
     */
    void ApplyRotationHistoryPreference(bool enabled);

    /** @brief Opens the files of this session again, without the rotated ones that were added to them. */
    void UndoRotatedFiles();

    /** @brief Whether a worker opens a file, which for a compressed file includes unpacking it. */
    [[nodiscard]] bool IsOpeningFile() const noexcept
    {
        return !mOpeningPath.isEmpty();
    }

    /** @brief The file that is being opened, or an empty string. */
    [[nodiscard]] const QString &OpeningPath() const noexcept
    {
        return mOpeningPath;
    }

    /** @brief How many bytes of that file are read. */
    [[nodiscard]] qint64 BytesRead() const noexcept
    {
        return mBytesRead.loadRelaxed();
    }

    /** @brief The size of that file, or 0 when it is not known. */
    [[nodiscard]] qint64 BytesTotal() const noexcept
    {
        return mBytesTotal.loadRelaxed();
    }

    /** @brief Asks to stop opening the current file and returns at once. The files behind it are still opened. */
    void RequestStop() noexcept;

    /** @brief The files that are not parsed yet: the one being opened, the ones behind it, and one to follow. */
    [[nodiscard]] QStringList WaitingFiles() const;

    /** @brief Whether files could not be opened and the user was not told yet, because others are still loading. */
    [[nodiscard]] bool HasOpenErrors() const noexcept
    {
        return !mPendingFailures.empty();
    }

signals:
    /** @brief A worker started or ended opening a file, or the files that can be undone changed. */
    void stateChanged();

    /** @brief The rows of the last source are gone. */
    void sourceReset();

    /** @brief The first rows of a source are about to arrive. The session already describes the source. */
    void loadingStarted();

    /** @brief All files are loaded, or the stream ended. The session is idle again. */
    void loadingFinished();

    /** @brief OpenFailures changed. */
    void openFailuresChanged();

    /** @brief MergedLogs changed. */
    void mergedLogsChanged();

private:
    /** @brief What the worker returns. It catches its own exceptions, because a future would lose their message. */
    struct OpenResult
    {
        /** @brief The opened file. Null when that failed or was cancelled. */
        std::shared_ptr<loglib::OpenedFile> file;
        std::string error;
        bool cancelled = false;
    };

    [[nodiscard]] const loglib::RegexTemplateCatalog &Templates() const noexcept;

    /** @brief Whether the source of a file that is opened now looks for rotated files later. */
    [[nodiscard]] bool RemembersRotatedFiles() const;

    /** @brief Ends the offer of separate tabs on the changes of the table that the user makes. */
    void ConnectMergedLogs();

    /** @brief Ends the offer if none of its logs, or only one, could be opened. */
    void KeepOpenedMergedLogs();

    /** @brief Forgets the rows of the session and everything that describes them. The source stays named. */
    void ForgetRows();

    /** @brief The source that a newly opened file makes up. */
    [[nodiscard]] loglib::SourceDescriptor FileSource(
        loglib::FormatSpec format, std::string path, std::string key
    ) const;

    /** @brief Keeps and logs why a file could not be followed. */
    void ReportFailedTail(const QString &path, const std::exception &error);

    /** @brief Keeps and logs why the program could not listen on the address of this session. */
    void ReportFailedListener(const QString &address, const QString &reason);

    /** @brief The options for a parser that fits the columns and the time zone of the model. */
    [[nodiscard]] loglib::ParserOptions MakeParserOptions() const;

    /** @brief Gives a live tail the row limit from the preferences, or waits until its rows are no longer held. */
    void ApplyRetention();

    /** @brief Opens a file, unpacks it if necessary, and turns every failure into a message. Runs on a worker. */
    [[nodiscard]] static OpenResult OpenFile(
        const std::filesystem::path &path, const loglib::DecompressedFile::Options &options
    );

    /** @brief Adds files to those that are open or waiting, and starts to open them if nothing else is loading. */
    void Enqueue(const QStringList &files, RotatedHistory history);

    /** @brief Stops everything that runs in this session and removes its rows. The session still describes them. */
    void RemoveRows();

    /** @brief Follows the file of the saved session that was just applied. */
    void ContinueLiveTail(RotatedHistory history);

    /**
     * @brief Resets the session and gives it a configuration.
     *
     * @param path Where the configuration is saved, for messages. Empty for a session from the store.
     */
    void StartWithConfiguration(
        loglib::LogConfiguration configuration, const QString &path, bool rowsFollow, SavedSession saved = {}
    );

    /**
     * @brief Follows a file in a session without rows.
     *
     * @param addRotated Whether to load its rotated files first.
     * @param rememberRotated Whether opening the saved session later should look for rotated files, too.
     * @return False if the file could not be opened, which is reported. The source of the session is unchanged then.
     */
    bool FollowFile(const QString &file, bool addRotated, bool rememberRotated);

    /** @brief The files that are open or waiting, each of them once. */
    [[nodiscard]] QStringList OpenAndWaitingFiles() const;

    /** @brief Remembers how to undo the rotated files that were added. */
    void RememberRotatedFiles(QStringList original, bool wasLiveTail);

    /**
     * @brief Saves the session and resets it, because a stream named next replaces it.
     *
     * If the session has no log, it keeps its columns and its view for the stream.
     */
    void LeaveCurrentSource(const QString &next);

    /** @brief Starts the worker that opens a file. */
    void OpenOnWorker(const QString &path);

    /** @brief Stops the worker that opens a file and waits for it. */
    void CancelOpening();

    /** @brief Takes the result of the worker. */
    void OnFileOpened();

    /** @brief Opens the next file after one could not be opened, or settles the session if there is none. */
    void ContinueAfterFailedFile();

    /** @brief Hands an opened file to the parser of the model. */
    void ParseFile(const QString &path, loglib::OpenedFile opened);

    /** @brief Continues after the model has parsed a source. */
    void OnParsed(StreamingResult result);

    /** @brief Reports what is wrong with the file that was parsed last. */
    void ReportParsedFile();

    /** @brief Reports the files that could not be opened. */
    void ReportOpenErrors();

    /** @brief Follows the file that waited for its rotated files, after the current event is handled. */
    void FollowWaitingFileLater();

    /** @brief Follows the file that waited for its rotated files. */
    void FollowWaitingFile();

    /** @brief Starts a live stream and saves the session. The session already describes its source. */
    void StartLiveStream(LiveStream stream);

    /** @brief Settles the session after the last source ended. */
    void Finish(StreamingResult result);

    LogSession &mSession;
    LogModel &mModel;
    SessionSource *mSource = nullptr;

    // Set while the model is reset, because the end of the old source needs no handling then.
    bool mResetting = false;

    QStringList mWaitingFiles;
    // Set once the model holds rows of this load, so that the next file adds to them.
    bool mAddsToRows = false;
    // Failures that wait until the other files have loaded, and those that the user can read.
    std::vector<OpenFailure> mPendingFailures;
    std::vector<OpenFailure> mOpenFailures;
    QString mListenError;
    std::vector<QStringList> mMergedLogs;
    // How many errors of the model are reported. The next file starts after them.
    std::size_t mReportedErrors = 0;
    QString mBundleWithView;

    // The file to follow after the waiting files.
    QString mFileToFollow;

    // The request that opened the current source turned rotated files off.
    bool mRotationOff = false;

    QStringList mFilesBeforeRotation;
    bool mWasLiveTailBeforeRotation = false;

    QString mOpeningPath;
    std::chrono::steady_clock::time_point mOpeningStartedAt;
    loglib::StopSource mStopSource;
    // The worker writes these, and the window reads them from time to time.
    QAtomicInteger<qint64> mBytesRead = 0;
    QAtomicInteger<qint64> mBytesTotal = 0;
    QFutureWatcher<OpenResult> mWatcher;
};

} // namespace logapp
