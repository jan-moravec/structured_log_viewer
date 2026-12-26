/**
 * @brief One opened log with everything that belongs to it.
 *
 * LogSession owns the models of a log and all of its state: the source, the filters, the unsaved changes, the counts
 * for the status bar and the workers that open and export files. A tab shows one session, but the session works the
 * same while another tab is selected.
 *
 * It knows nothing about widgets. The window calls its functions and follows its signals. LogSessionView in the views
 * folder is the widget for a session, and SessionHistoryManager saves sessions between runs of the program.
 */
#pragma once

#include "session/filter_validation.hpp"
#include "session/log_session_presentation.hpp"
#include "support/diagnostics_loggers.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_view.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/input/file_loading.hpp>

#include <jspdlog/jspdlog.h>

#include <QAtomicInteger>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <memory>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

enum class EnumColumnsChangeReason : int;
class AnchorManager;
class HighlightRuleSet;
class LogFilterModel;
class LogModel;
class RowOrderProxyModel;
class SessionHistoryManager;
class ThemeControl;

/**
 * @brief The state of one opened log, without the widgets that show it.
 *
 * A change goes through a function of this class, which applies it, marks the session as changed if the user would lose
 * something, and emits the signals. The session also follows its own model, so its counts and filters are right in a
 * tab that is not selected.
 */
class LogSession : public QObject
{
    Q_OBJECT

public:
    /** @brief Whether rows are arriving, and from what. */
    enum class Mode : int
    {
        Idle,
        Static,
        LiveTail,
    };

    /**
     * @brief Creates an empty session with its models.
     *
     * @param theme Gives the model its colors. Not owned, and may be null.
     * @param historyManager Saves the session. Not owned, must outlive the session, and may be null.
     * @param loggers The program's diagnostics loggers. The session binds its identity to both.
     * @param id Identity of the session. An invalid value takes the next one.
     */
    explicit LogSession(
        ThemeControl *theme = nullptr,
        SessionHistoryManager *historyManager = nullptr,
        QObject *parent = nullptr,
        const DiagnosticsLoggers &loggers = {},
        SessionInstanceId id = {}
    );
    /** @brief Waits for running workers and then deletes the models. */
    ~LogSession() override;

    LogSession(const LogSession &) = delete;
    LogSession &operator=(const LogSession &) = delete;
    LogSession(LogSession &&) = delete;
    LogSession &operator=(LogSession &&) = delete;

    /**
     * @brief Tells whether this session may be closed or replaced without asking the user.
     *
     * Unsaved filters of a session that is saved on its own do not need a question. Changes in the open highlight rules
     * editor always do, because the saved session does not contain them.
     */
    [[nodiscard]] SessionCloseDecision CloseDecision() const noexcept;

    /** @brief The kind of source, which a saved workspace needs to know what it can open again. */
    [[nodiscard]] SessionSourceMode SourceMode() const noexcept;

    /**
     * @brief Collects everything that a tab title, its tooltip and the window title show about this session.
     *
     * The title of the tab is the first of these that is set: the name the user gave, the name of the opened file, the
     * name of the stream, and the name from a restored workspace.
     */
    [[nodiscard]] SessionPresentationSnapshot PresentationSnapshot() const;

    /**
     * @brief Whether nothing is open in this session.
     *
     * A log without a single valid row still counts as open. A tab restored without its stream does not, and neither
     * does a source that a loaded configuration names but that was not opened, even though both give the tab a name.
     */
    [[nodiscard]] bool IsBlank() const;

    [[nodiscard]] AnchorManager *Anchors() const noexcept;
    [[nodiscard]] HighlightRuleSet *Highlights() const noexcept;
    [[nodiscard]] LogModel *Model() const noexcept;
    /** @brief The proxy between the model and the filter, which can show the newest rows first. */
    [[nodiscard]] RowOrderProxyModel *RowOrderProxy() const noexcept;
    /** @brief The model that the table shows, with the filters and the sort applied. */
    [[nodiscard]] LogFilterModel *FilterProxy() const noexcept;

    /** @brief Whether the filters or highlight rules have unsaved changes. See also HasUnsavedChanges. */
    [[nodiscard]] bool IsFiltersDirty() const noexcept
    {
        return mFiltersDirty;
    }

    /** @brief Whether the highlight rules editor holds changes that were not applied yet. */
    [[nodiscard]] bool HasDirtyHighlightEditorDraft() const noexcept
    {
        return mHighlightEditorDraft.has_value() && mHighlightEditorDraft->isDirty();
    }

    /** @brief Whether closing this session would lose changes to the filters or the highlight rules. */
    [[nodiscard]] bool HasUnsavedChanges() const noexcept
    {
        return mFiltersDirty || HasDirtyHighlightEditorDraft();
    }

    /**
     * @brief Keeps the content of the highlight rules editor while another tab is selected.
     *
     * A draft with changes counts as an unsaved change. Pass nullopt when the editor closes.
     */
    void SetHighlightEditorDraft(std::optional<HighlightRulesEditorDraft> draft);

    void ClearHighlightEditorDraft();

    [[nodiscard]] const std::optional<HighlightRulesEditorDraft> &HighlightEditorDraft() const noexcept
    {
        return mHighlightEditorDraft;
    }

    /** @brief Records that the user changed the filters or the highlight rules, so that closing asks to save them. */
    void MarkFiltersDirty();

    /** @brief Records that the filters and highlight rules are saved. */
    void ClearFiltersDirty();

    /** @brief Whether the sort of a loaded configuration still waits until all rows are there. */
    [[nodiscard]] bool HasPendingApplySortFromConfig() const noexcept
    {
        return mPendingApplySortFromConfig;
    }

    /**
     * @brief Makes the sort of the view wait for the rows, or ends the wait. Sorting once at the end is much faster.
     */
    void SetPendingApplySortFromConfig(bool pending) noexcept;

    /** @brief The filters of the Filters menu by their id. SimpleLeafOrder has their order. */
    [[nodiscard]] const std::unordered_map<std::string, loglib::FilterCondition> &SimpleLeaves() const noexcept
    {
        return mSimpleLeaves;
    }

    [[nodiscard]] const std::vector<std::string> &SimpleLeafOrder() const noexcept
    {
        return mSimpleLeafOrder;
    }

    /**
     * @brief Adds a filter to the Filters menu, or replaces the one with the same id. A replaced filter moves to the
     * end.
     *
     * Like the other functions that change the filters, it compiles and applies them, marks the session as changed and
     * emits filtersChanged.
     */
    void SetFilter(const std::string &id, loglib::FilterCondition condition);

    /** @brief Removes one filter of the Filters menu. An unknown id removes nothing. */
    void RemoveFilter(const std::string &id);

    /** @brief Removes every filter, also the ones that only the advanced editor can show. */
    void ClearFilters();

    /** @brief Like ClearFilters, but does not count as a change by the user. Call it before a new source opens. */
    void ResetFilters();

    /**
     * @brief Replaces every filter with an expression from the advanced editor.
     *
     * The conditions that the filter editor can show go to the Filters menu. The rest of the expression is kept as it
     * is.
     */
    void SetFilterExpression(loglib::FilterExpression expression);

    /**
     * @brief Applies the filters of a view that SetView installed, once the columns are in place.
     *
     * The session counts as saved afterwards. Returns the filters that were dropped because they do not fit the
     * columns.
     */
    [[nodiscard]] std::vector<FilterValidationFailure> RestoreFilters();

    /**
     * @brief Replaces the highlight rules because the user edited them, and marks the session as changed. Highlights
     * tells how many of them match no column.
     */
    void SetHighlightRules(std::vector<loglib::HighlightRule> rules);

    /** @brief Applies the highlight rules of a view that SetView installed, once the columns are in place. */
    void RestoreHighlightRules();

    /**
     * @brief The filter, sort, highlight rules and anchors of this session. Everything in it refers to columns by keys.
     */
    [[nodiscard]] const loglib::SessionView &View() const noexcept
    {
        return mView;
    }

    /**
     * @brief Installs the view of a loaded configuration. Nothing in it takes effect yet.
     *
     * Its parts need the columns of the same configuration, so load those next. Then call RestoreFilters and
     * RestoreHighlightRules, and apply the sort and the anchors.
     */
    void SetView(loglib::SessionView view);

    /** @brief Copies the current sort and anchors into the view, so that View matches what the user sees. */
    void UpdateView();

    /** @brief The configuration of this session: the columns of the model, the updated view, and the given source. */
    [[nodiscard]] loglib::LogConfiguration BuildConfiguration(std::optional<loglib::SourceDescriptor> source);

    [[nodiscard]] Mode SessionMode() const noexcept
    {
        return mMode;
    }

    /** @brief The mode that ended last. Idle if nothing was opened yet. */
    [[nodiscard]] Mode LastTerminalMode() const noexcept
    {
        return mLastTerminalMode;
    }

    /**
     * @brief The current mode, or the one that ended last. A stopped live tail still counts as a live tail this way.
     */
    [[nodiscard]] Mode EffectiveTerminalMode() const noexcept
    {
        return (mMode != Mode::Idle) ? mMode : mLastTerminalMode;
    }

    /** @brief Whether rows are arriving or may still arrive. */
    [[nodiscard]] bool IsSessionActive() const noexcept
    {
        return mMode != Mode::Idle;
    }

    /** @brief Whether a live source is running. False after it stopped, see EffectiveTerminalMode. */
    [[nodiscard]] bool IsLiveTailSession() const noexcept
    {
        return mMode == Mode::LiveTail;
    }

    /** @brief Changes the mode. Going to Idle remembers the mode that ended. */
    void SetMode(Mode mode);

    /** @brief Goes back to Idle and also forgets the mode that ended, as if nothing had been opened. */
    void ResetMode();

    /**
     * @brief Whether the view of a live stream scrolls to new rows.
     *
     * Each session has its own value, so scrolling back in one tab does not stop another tab from following.
     */
    [[nodiscard]] bool FollowsNewest() const noexcept
    {
        return mFollowsNewest;
    }

    /** @brief Turns following new rows on or off. ResetStreamingProgress turns it on for a new stream. */
    void SetFollowsNewest(bool follows) noexcept
    {
        mFollowsNewest = follows;
    }

    /**
     * @brief Whether a new source is replacing the current one, so that the end of the current one needs no handling.
     */
    [[nodiscard]] bool IsSessionSwitchInProgress() const noexcept
    {
        return mSessionSwitchInProgress;
    }

    void SetSessionSwitchInProgress(bool inProgress) noexcept;

    /** @brief The number of rows, as the model reported it last. */
    [[nodiscard]] qsizetype StreamingLineCount() const noexcept
    {
        return mStreamingLineCount;
    }

    void SetStreamingLineCount(qsizetype count) noexcept;

    /** @brief The number of parse errors, as the model reported it last. */
    [[nodiscard]] qsizetype StreamingErrorCount() const noexcept
    {
        return mStreamingErrorCount;
    }

    void SetStreamingErrorCount(qsizetype count);

    /** @brief How many errors of the model the parse errors dock already received. The next batch starts after them. */
    [[nodiscard]] std::size_t StreamingErrorsCut() const noexcept
    {
        return mStreamingErrorsCut;
    }

    void SetStreamingErrorsCut(std::size_t cut) noexcept;

    /** @brief Whether the current source has delivered a row. Until then, a static file counts as being parsed. */
    [[nodiscard]] bool FirstStreamingBatchSeen() const noexcept
    {
        return mFirstStreamingBatchSeen;
    }

    void SetFirstStreamingBatchSeen(bool seen);

    /** @brief Whether the source is currently not available, for example because a followed file was deleted. */
    [[nodiscard]] bool IsSourceWaiting() const noexcept
    {
        return mSourceWaiting;
    }

    void SetSourceWaiting(bool waiting);

    /** @brief Whether the status should mention that the followed file was just rotated. */
    [[nodiscard]] bool IsRotationFlashActive() const noexcept
    {
        return mRotationFlashActive;
    }

    /** @brief Starts the notice about a rotation, or shows it longer if it is already on. */
    void TriggerRotationFlash();

    /** @brief How long the notice about a rotation stays. */
    static constexpr int ROTATION_FLASH_DURATION_MS = 3000;

    /** @brief The name of the source for the user, such as a path or an address. */
    [[nodiscard]] const QString &StreamingFileName() const noexcept
    {
        return mStreamingFileName;
    }

    void SetStreamingFileName(QString fileName);

    void ClearStreamingFileName();

    /** @brief Sets the title for a tab without a source, such as one restored from a workspace whose stream is gone. */
    void SetFallbackTabLabel(QString label);

    /**
     * @brief Sets the title the user gave this tab. An empty one brings the automatic title back.
     *
     * A title longer than MAX_TAB_LABEL_LENGTH is cut.
     */
    void SetCustomTabLabel(QString label);

    [[nodiscard]] const QString &CustomTabLabel() const noexcept
    {
        return mCustomTabLabel;
    }

    /** @brief The longest title a user can give a tab. */
    static constexpr int MAX_TAB_LABEL_LENGTH = 256;

    /** @brief What is open, and how to open it again. Not set for an empty tab. */
    [[nodiscard]] const std::optional<loglib::SourceDescriptor> &CurrentSource() const noexcept
    {
        return mCurrentSource;
    }

    void SetCurrentSource(std::optional<loglib::SourceDescriptor> source);

    /** @brief Forgets the source, and the fallback title with it. */
    void ResetCurrentSource();

    /**
     * @brief Makes a newly opened file the source of this session.
     *
     * Whether its rotated siblings are followed comes from the preference and from the command line, see
     * ShouldAutoDetectRotationHistory.
     *
     * @param path Path as the user sees it.
     * @param key Path key that detects a file opened twice.
     */
    void SetFileSource(loglib::FormatSpec format, std::string path, std::string key);

    /**
     * @brief Adds one more file to the source, unless it is already part of it.
     *
     * Does nothing when the source is not a set of files.
     */
    void AddSourceFile(const std::string &path, const std::string &key);

    /**
     * @brief Takes over the preference to follow rotated siblings after the user changed it.
     *
     * This also ends the opt-out from the command line, because the user made a newer choice.
     */
    void ApplyRotationHistoryPreference(bool enabled);

    /** @brief Pauses or resumes the running stream. Does nothing when there is none. */
    void SetPaused(bool paused);

    /** @brief Ends the running stream and keeps the rows it delivered. Does nothing when there is none. */
    void StopStreaming();

    /** @brief Files that are opened one after another into this session and are still waiting. */
    [[nodiscard]] const QStringList &PendingOpenFiles() const noexcept
    {
        return mPendingOpenFiles;
    }

    void SetPendingOpenFiles(QStringList files);

    /** @brief Queues more files behind those already waiting. */
    void AppendPendingOpenFiles(QStringList files);

    /** @brief Takes the next waiting file off the queue. The queue must not be empty. */
    [[nodiscard]] QString TakeNextPendingOpenFile();

    void ClearPendingOpenFiles();

    [[nodiscard]] const std::vector<std::string> &PendingOpenErrors() const noexcept
    {
        return mPendingOpenErrors;
    }

    /** @brief Remembers why a file could not be opened, so all failures of one open are shown together. */
    void AddPendingOpenError(std::string error);

    /** @brief Hands out the collected open errors and forgets them. */
    [[nodiscard]] std::vector<std::string> TakePendingOpenErrors() noexcept;

    void ClearPendingOpenErrors() noexcept;

    /** @brief Forgets both the waiting files and the collected open errors. */
    void ClearPendingOpenQueues() noexcept;

    /** @brief The errors for the parse errors dock, while it shows another session. */
    [[nodiscard]] const SessionParseErrorLog &ParseErrorLog() const noexcept
    {
        return mParseErrorLog;
    }

    /** @brief Stores what the parse errors dock shows for this session, so it can show it again later. */
    void SetParseErrorLog(SessionParseErrorLog log) noexcept;

    /**
     * @brief Adds a batch of errors while the parse errors dock shows another session.
     *
     * @param title Heading of the batch.
     * @param source Path of the file the errors belong to, or empty.
     */
    void AppendParseErrors(QString title, QString source, const std::vector<loglib::ParseError> &errors);

    /**
     * @brief Forgets the stored errors after the user cleared them.
     *
     * The dock still counts as shown once, so the next error does not raise it again.
     */
    void ClearParseErrors() noexcept;

    /** @brief Forgets the stored errors for a new source. The dock may come to the front again for its first error. */
    void ResetParseErrorLog() noexcept;

    [[nodiscard]] const SessionPendingPresentation &PendingPresentation() const noexcept
    {
        return mPendingPresentation;
    }

    /** @brief Keeps a status bar message until this tab is selected. A newer message replaces it. */
    void QueueStatusMessage(QString message, int timeoutMs) noexcept
    {
        mPendingPresentation.statusMessage = std::move(message);
        mPendingPresentation.statusTimeoutMs = timeoutMs;
    }

    /** @brief Keeps an error dialog until this tab is selected. The tab shows that something failed until then. */
    void QueueFailureNotice(QString title, QString message) noexcept
    {
        mPendingPresentation.failureTitle = std::move(title);
        mPendingPresentation.failureMessage = std::move(message);
        emit presentationChanged();
    }

    /** @brief Brings the parse errors dock to the front when this tab is selected. */
    void QueueParseErrorsRaise() noexcept
    {
        mPendingPresentation.raiseParseErrors = true;
    }

    /** @brief Hands out what waited for this tab to be selected, and forgets it. */
    [[nodiscard]] SessionPendingPresentation TakePendingPresentation() noexcept
    {
        SessionPendingPresentation taken = std::move(mPendingPresentation);
        mPendingPresentation = {};
        if (!taken.failureTitle.isEmpty() || !taken.failureMessage.isEmpty())
        {
            emit presentationChanged();
        }
        return taken;
    }

    [[nodiscard]] const SessionFindQueryState &FindQuery() const noexcept
    {
        return mFindQuery;
    }

    /** @brief Stores the query of the find bar, so it returns with the tab. */
    void SetFindQuery(SessionFindQueryState query) noexcept;

    [[nodiscard]] const SessionHistogramState &HistogramState() const noexcept
    {
        return mHistogramState;
    }

    /** @brief Stores the bucket size the user chose, so it returns with the tab. */
    void SetHistogramState(SessionHistogramState state) noexcept;

    [[nodiscard]] const SessionRecordDetailPin &RecordDetailPin() const noexcept
    {
        return mRecordDetailPin;
    }

    /** @brief Stores the record the detail dock shows, so it returns with the tab. */
    void SetRecordDetailPin(SessionRecordDetailPin pin) noexcept;

    [[nodiscard]] const SessionAnchorsSelection &AnchorsSelection() const noexcept
    {
        return mAnchorsSelection;
    }

    /** @brief Stores the anchor selected in the anchors dock, so it returns with the tab. */
    void SetAnchorsSelection(SessionAnchorsSelection selection) noexcept;

    /** @brief The file to follow once its rotated siblings are loaded. Empty if there is none. */
    [[nodiscard]] const QString &PendingLiveTailPrimary() const noexcept
    {
        return mPendingLiveTailPrimary;
    }

    /** @brief The row limit for that live tail. */
    [[nodiscard]] std::size_t PendingLiveTailRetention() const noexcept
    {
        return mPendingLiveTailRetention;
    }

    /** @brief Whether a live tail starts after the files that are loading now. */
    [[nodiscard]] bool HasPendingLiveTailPromotion() const noexcept
    {
        return !mPendingLiveTailPrimary.isEmpty() || mPendingLiveTailRetention != 0;
    }

    /**
     * @brief Remembers to follow a file after its rotated siblings are loaded.
     *
     * @param primary The file to follow.
     * @param retention The row limit of the live tail.
     */
    void SetPendingLiveTailPromotion(QString primary, std::size_t retention);

    void ClearPendingLiveTailPromotion() noexcept;

    /** @brief Whether the command line turned off following rotated siblings, whatever the preference says. */
    [[nodiscard]] bool DisableRotationHistoryOverride() const noexcept
    {
        return mDisableRotationHistoryOverride;
    }

    void SetDisableRotationHistoryOverride(bool disable) noexcept;

    /** @brief The files the user asked for before their rotated siblings were added, so that this can be undone. */
    [[nodiscard]] const QStringList &LastRotationExpansionOriginalInputs() const noexcept
    {
        return mLastRotationExpansionOriginalInputs;
    }

    /** @brief Whether undoing has to start a live tail again. */
    [[nodiscard]] bool LastRotationExpansionWasLiveTail() const noexcept
    {
        return mLastRotationExpansionWasLiveTail;
    }

    void SetLastRotationExpansion(QStringList originalInputs, bool wasLiveTail);

    /** @brief Hands out the file to follow and its row limit, and forgets them. */
    [[nodiscard]] std::pair<QString, std::size_t> TakePendingLiveTailPromotion() noexcept;

    void ClearRotationExpansionUndoState() noexcept;

    /** @brief The id under which the history stores this session. Empty until it is saved for the first time. */
    [[nodiscard]] const QString &AutoSaveUuid() const noexcept
    {
        return mAutoSaveUuid;
    }

    /** @brief Whether the id is in the list of sessions to restore at the next start, see SessionHistoryManager. */
    [[nodiscard]] bool IsAutoSaveUuidPublished() const noexcept
    {
        return mAutoSaveUuidPublished;
    }

    void SetAutoSaveUuid(QString uuid);

    void SetAutoSaveUuidPublished(bool published) noexcept;

    void ClearAutoSaveUuid() noexcept;

    /** @brief Separates this session from its entry in the history, so that it is not restored at the next start. */
    void DetachAutoSaveUuid();

    /**
     * @brief The id for restoring this session at the next start, or an empty string if that is not possible.
     *
     * Files can be restored, and so can a configuration without a source. A stream cannot.
     */
    [[nodiscard]] QString RestorableSessionUuid() const noexcept;

    /**
     * @brief Whether a session that ended in this mode is saved on its own instead of asking the user.
     *
     * Only files that were read once qualify. A followed file can be restored after quitting, but closing its tab still
     * asks, because its rows may be gone.
     */
    [[nodiscard]] bool ShouldAutoSaveAfterStreaming(Mode justFinishedMode) const noexcept;

    /**
     * @brief Whether this session can be saved for a later restore.
     *
     * That needs a history and a file as the source, which may also be a followed one. Without a source, the session
     * must have been saved before.
     */
    [[nodiscard]] bool CanPersistRestorableSnapshot() const noexcept;

    /** @brief Whether the preference and the command line allow to look for rotated siblings of a file. */
    [[nodiscard]] bool ShouldAutoDetectRotationHistory() const;

    /** @brief Like ShouldAutoDetectRotationHistory, but the source of this session can also turn it off. */
    [[nodiscard]] bool EffectiveAutoDetectRotationHistory() const;

    /** @brief Runs since the live tail started. */
    [[nodiscard]] const QElapsedTimer &LiveTailElapsedTimer() const noexcept
    {
        return mLiveTailElapsedTimer;
    }

    void StartLiveTailElapsedTimer() noexcept
    {
        mLiveTailElapsedTimer.start();
    }

    /**
     * @brief What the open worker returns. The worker catches its own exceptions, because a future can only carry
     * them as an unspecific Qt exception that has lost the message.
     */
    struct OpenResult
    {
        /** @brief The opened file. Null when the open failed or was cancelled. */
        std::shared_ptr<loglib::OpenedFile> file;

        /** @brief The message of the failure. Empty when the open succeeded or was cancelled. */
        std::string error;

        /** @brief Whether the stop token cancelled the open. */
        bool cancelled = false;
    };

    using DecompressionWatcher = QFutureWatcher<OpenResult>;
    using ExportWatcher = QFutureWatcher<void>;

    /** @brief Null until EnsureDecompressionWatcher creates it. */
    [[nodiscard]] DecompressionWatcher *DecompressionWatcherPtr() const noexcept
    {
        return mDecompressionWatcher;
    }

    /**
     * @brief Watches the worker that opens a file. The first call creates it, and the caller then connects its signals.
     */
    [[nodiscard]] DecompressionWatcher *EnsureDecompressionWatcher();

    /** @brief Waits for the worker that opens a file and discards its result. */
    void DrainDecompressionWatcher() noexcept;

    /** @brief Waits for the export worker and discards how it ended. */
    void DrainExportWatcher() noexcept;

    /** @brief Null until EnsureExportWatcher creates it. */
    [[nodiscard]] ExportWatcher *ExportWatcherPtr() const noexcept
    {
        return mExportWatcher;
    }

    /** @brief Watches the export worker. The first call creates it, and the caller then connects its signals. */
    [[nodiscard]] ExportWatcher *EnsureExportWatcher();

    /**
     * @brief Finds the visible row to jump to for a point in time.
     *
     * Without a user sort this is the earliest row at or after the time, and with one the first such row in the order
     * on screen. Rows without a timestamp are skipped.
     *
     * @param timeCol Column with the timestamps.
     * @param targetMicros Microseconds since the epoch.
     * @return Row of the source model, or -1 if there is none.
     */
    [[nodiscard]] int FindFirstRowAtOrAfterTimestamp(int timeCol, std::int64_t targetMicros) const;

    /** @brief The column with exactly these keys, or -1. */
    [[nodiscard]] int FindColumnIndexByKeys(const std::vector<std::string> &keys) const;

    /** @brief The session bundle whose own configuration is used when it opens. Empty for any other file. */
    [[nodiscard]] const QString &ApplyEmbeddedBundleConfigForPath() const noexcept
    {
        return mApplyEmbeddedBundleConfigForPath;
    }

    [[nodiscard]] bool ShouldApplyEmbeddedBundleConfig() const noexcept
    {
        return !mApplyEmbeddedBundleConfigForPath.isEmpty();
    }

    void SetApplyEmbeddedBundleConfigForPath(QString bundlePath) noexcept;

    void ClearApplyEmbeddedBundleConfig() noexcept;

    /** @brief Whether a worker is opening a file, which for a compressed file includes unpacking it. */
    [[nodiscard]] bool IsDecompressionInFlight() const noexcept
    {
        return mDecompressionInFlight;
    }

    /**
     * @brief Marks the start of opening a file on a worker and clears the progress and stop request of the last one.
     *
     * @param originalPath File the user opened.
     * @param totalBytes Size of the file, or 0 when it is not known.
     */
    void BeginDecompression(QString originalPath, qint64 totalBytes);

    /**
     * @brief Marks the end of opening a file and forgets its path.
     *
     * The start time and the stop request stay readable for the report that follows.
     */
    void EndDecompression();

    /**
     * @brief Stops opening a file and waits for the worker.
     *
     * An embedded configuration that waited for this file is given up too.
     *
     * @return Whether a file was being opened.
     */
    bool CancelDecompression();

    /**
     * @brief Publishes how far the worker has read. Safe to call from the worker.
     *
     * @param totalBytes Size of the file, or 0 when it is not known.
     */
    void ReportDecompressionProgress(qint64 bytesIn, qint64 totalBytes) noexcept;

    /**
     * @brief Asks the running open or export to stop and returns at once.
     *
     * The operation then finishes as cancelled. Does nothing when no operation is running.
     */
    void RequestOperationStop() noexcept;

    /** @brief Counts the opened files, so that a late report of an earlier one can be recognized. */
    [[nodiscard]] std::uint64_t DecompressionGeneration() const noexcept
    {
        return mDecompressionGeneration;
    }

    [[nodiscard]] const QString &DecompressionOriginalPath() const noexcept
    {
        return mDecompressionOriginalPath;
    }

    [[nodiscard]] std::chrono::steady_clock::time_point DecompressionStartedAt() const noexcept
    {
        return mDecompressionStartedAt;
    }

    [[nodiscard]] const loglib::StopSource &DecompressionStopSource() const noexcept
    {
        return mDecompressionStopSource;
    }

    [[nodiscard]] const loglib::StopSource &ExportStopSource() const noexcept
    {
        return mExportStopSource;
    }

    /** @brief How many bytes of the file the worker has read. */
    [[nodiscard]] qint64 DecompressionBytesIn() const noexcept
    {
        return mDecompressionBytesIn.loadRelaxed();
    }

    /** @brief The size of the file being opened, or 0 when it is not known. */
    [[nodiscard]] qint64 DecompressionTotalBytesIn() const noexcept
    {
        return mDecompressionTotalBytesIn.loadRelaxed();
    }

    /** @brief How many rows the running or last export has written. */
    [[nodiscard]] qint64 ExportRowsWritten() const noexcept
    {
        return mExportRowsWritten.loadRelaxed();
    }

    /** @brief How many rows the running export has to write. */
    [[nodiscard]] qint64 ExportRowsTotal() const noexcept
    {
        return mExport.totalRows;
    }

    /** @brief How many matching rows are kept to tell the position of the current match. */
    static constexpr int MAX_FIND_MATCH_COUNT = 10000;

    /** @brief The result of one search, kept so that stepping through the matches does not search again. */
    struct FindMatchCache
    {
        QString needle;
        bool wildcards = false;
        bool regularExpressions = false;
        /** @brief Whether sortedRows is incomplete or the search stopped before the last row. */
        bool overflowed = false;
        /** @brief Rows of the source model that match, in ascending order. */
        std::vector<int> sortedRows;
        /** @brief The number of matches. There may be more if overflowed is set. */
        uint32_t totalMatches = 0;
        /** @brief The number of matches in each bucket of the overview rail. */
        std::vector<uint32_t> bucketCounts;
    };

    [[nodiscard]] const std::optional<FindMatchCache> &FindMatchCacheState() const noexcept
    {
        return mFindMatchCache;
    }

    void SetFindMatchCache(FindMatchCache cache) noexcept;

    /**
     * @brief Drops the find matches because the rows changed, and asks for a new search.
     *
     * The session does this itself when its model or its filter changes. Call it after a change that neither of them
     * reports, such as hiding a column.
     */
    void InvalidateFindMatches();

    /** @brief Drops the find matches without asking for a new search. */
    void ResetFindMatchCache() noexcept
    {
        mFindMatchCache.reset();
    }

    [[nodiscard]] bool IsExportInFlight() const noexcept
    {
        return mExportInFlight;
    }

    /** @brief Counts the exports, so that a late report of an earlier one can be recognized. */
    [[nodiscard]] std::uint64_t ExportGeneration() const noexcept
    {
        return mExportGeneration;
    }

    /** @brief What the window shows about an export while it runs and when it ends. */
    struct ExportDetails
    {
        QString destinationPath;

        /** @brief Name of the format for the message at the end. */
        QString formatLabel;

        qint64 totalRows = 0;

        /** @brief Whether this is a session bundle, which has its own messages. */
        bool isBundle = false;
    };

    /** @brief Marks the start of an export and clears the progress and stop request of the last one. */
    void BeginExport(ExportDetails details);

    /**
     * @brief Marks the end of the export and forgets its details.
     *
     * The start time and the number of written rows stay readable for the report that follows.
     */
    void EndExport();

    /**
     * @brief Stops the export and waits for the worker.
     *
     * @return Whether an export was running.
     */
    bool CancelExport();

    /** @brief Publishes how many rows are written. Safe to call from the worker. */
    void ReportExportProgress(qint64 rowsWritten) noexcept;

    [[nodiscard]] bool IsExportBundle() const noexcept
    {
        return mExport.isBundle;
    }

    [[nodiscard]] const QString &ExportDestinationPath() const noexcept
    {
        return mExport.destinationPath;
    }

    [[nodiscard]] const QString &ExportFormatLabel() const noexcept
    {
        return mExport.formatLabel;
    }

    [[nodiscard]] std::chrono::steady_clock::time_point ExportStartedAt() const noexcept
    {
        return mExportStartedAt;
    }

    /** @brief Forgets the counts, the status and the name of the last source, before another one opens. */
    void ResetStreamingCountersAndFileName();

    /** @brief Resets the counts for a new stream and follows its new rows. The name of the source stays. */
    void ResetStreamingProgress();

    /** @brief Identifies this session while the program runs. The id in the history is AutoSaveUuid. */
    [[nodiscard]] SessionInstanceId InstanceId() const noexcept
    {
        return mInstanceId;
    }

    /** @brief The diagnostics logger for this session's loglib calls, with the session's identity bound. */
    [[nodiscard]] const jspdlog::json_logger &Logger() const noexcept
    {
        return mLogger;
    }

    /** @brief The program's own diagnostics logger for this session, with the session's identity bound. */
    [[nodiscard]] const jspdlog::json_logger &AppLogger() const noexcept
    {
        return mAppLogger;
    }

signals:
    /**
     * @brief What a tab shows may have changed: its title, what the session is doing, or the mark for unsaved changes.
     *
     * It is not emitted for the number of rows, because the model reports that itself.
     */
    void presentationChanged();

    /** @brief HasUnsavedChanges may have changed. */
    void filtersDirtyChanged(bool dirty);

    /** @brief The notice about a rotation came or went. */
    void rotationFlashChanged(bool active);

    /** @brief The set of filters changed. A menu that lists them has to be built again. */
    void filtersChanged();

    /** @brief The rows changed since the last search, so the number of matches has to be determined again. */
    void findMatchesOutdated();

    /** @brief A live stream brought its first rows, so the widths of the columns can be fitted to them. */
    void firstLiveRowsArrived();

private:
    /** @brief Follows the model, so that the state of the session is right whether or not a tab shows it. */
    void ConnectModel();

    /** @brief Takes over the number of rows, and notices the first rows of a live stream. */
    void OnLineCountChanged(qsizetype count);

    /** @brief Keeps the enumeration filters and the sort in step with a dictionary that changed. */
    void OnEnumColumnsChanged(EnumColumnsChangeReason reason, int columnIndex);

    /** @brief Adds a condition to the ones the Filters menu lists, under a new id. */
    void AppendSimpleLeaf(loglib::FilterCondition condition);

    /** @brief Removes a condition from the ones the Filters menu lists. */
    void EraseSimpleLeaf(const std::string &id);

    /** @brief Builds the expression of the view from the simple leaves and the given other parts, and applies it. */
    void InstallExpression(std::vector<loglib::FilterExpression> advanced);

    /** @brief Compiles the expression of the view for the current columns and hands it to the filter model. */
    void CompileExpression();

    /** @brief Not owned. Null in a window without a history, and the session is then never saved on its own. */
    SessionHistoryManager *mHistoryManager = nullptr;

    // The models refer to each other, so the destructor deletes them in the reverse order.
    AnchorManager *mAnchors = nullptr;
    HighlightRuleSet *mHighlights = nullptr;
    LogModel *mModel = nullptr;
    RowOrderProxyModel *mRowOrderProxyModel = nullptr;
    LogFilterModel *mSortFilterProxyModel = nullptr;

    bool mFiltersDirty = false;

    bool mPendingApplySortFromConfig = false;

    // The filters of the Filters menu by id, and the order in which it lists them.
    std::unordered_map<std::string, loglib::FilterCondition> mSimpleLeaves;
    std::vector<std::string> mSimpleLeafOrder;

    // Set while the filter follows a dictionary, so that a nested signal does not see a half-updated filter.
    bool mApplyingEnumRebuild = false;
    // The filter was compiled while one of its columns did not exist, so it has to be compiled again for new columns.
    bool mFilterMissesColumns = false;
    bool mFollowsNewest = true;

    Mode mMode = Mode::Idle;
    Mode mLastTerminalMode = Mode::Idle;

    bool mSessionSwitchInProgress = false;

    qsizetype mStreamingLineCount = 0;
    qsizetype mStreamingErrorCount = 0;
    std::size_t mStreamingErrorsCut = 0;
    bool mFirstStreamingBatchSeen = false;
    bool mSourceWaiting = false;

    bool mRotationFlashActive = false;

    // Counts the rotations, so that only the timer of the last one ends the flash.
    std::uint64_t mRotationFlashGeneration = 0;

    QString mStreamingFileName;

    QString mFallbackTabLabel;

    QString mCustomTabLabel;

    std::optional<loglib::SourceDescriptor> mCurrentSource;

    loglib::SessionView mView;

    QStringList mPendingOpenFiles;
    std::vector<std::string> mPendingOpenErrors;

    SessionParseErrorLog mParseErrorLog;
    SessionPendingPresentation mPendingPresentation;
    SessionFindQueryState mFindQuery;
    std::optional<HighlightRulesEditorDraft> mHighlightEditorDraft;
    SessionHistogramState mHistogramState;
    SessionRecordDetailPin mRecordDetailPin;
    SessionAnchorsSelection mAnchorsSelection;

    QString mPendingLiveTailPrimary;
    std::size_t mPendingLiveTailRetention = 0;

    bool mDisableRotationHistoryOverride = false;
    QStringList mLastRotationExpansionOriginalInputs;
    bool mLastRotationExpansionWasLiveTail = false;

    QString mAutoSaveUuid;
    bool mAutoSaveUuidPublished = false;

    QString mApplyEmbeddedBundleConfigForPath;

    bool mDecompressionInFlight = false;
    std::uint64_t mDecompressionGeneration = 0;
    QString mDecompressionOriginalPath;
    std::chrono::steady_clock::time_point mDecompressionStartedAt;

    bool mExportInFlight = false;
    std::uint64_t mExportGeneration = 0;
    ExportDetails mExport;
    std::chrono::steady_clock::time_point mExportStartedAt;

    loglib::StopSource mDecompressionStopSource;
    loglib::StopSource mExportStopSource;

    // The workers write these, and the window reads them from time to time.
    QAtomicInteger<qint64> mDecompressionBytesIn = 0;
    QAtomicInteger<qint64> mDecompressionTotalBytesIn = 0;
    QAtomicInteger<qint64> mExportRowsWritten = 0;

    std::optional<FindMatchCache> mFindMatchCache;

    QElapsedTimer mLiveTailElapsedTimer;

    // Created on first use, with this session as the parent.
    DecompressionWatcher *mDecompressionWatcher = nullptr;
    ExportWatcher *mExportWatcher = nullptr;

    SessionInstanceId mInstanceId;
    jspdlog::json_logger mAppLogger;
    jspdlog::json_logger mLogger;
};
