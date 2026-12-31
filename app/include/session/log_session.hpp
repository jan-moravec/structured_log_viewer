/**
 * @brief One opened log with everything that belongs to it.
 *
 * LogSession owns the models of a log and all of its state: the source, the filters, the unsaved changes and the counts
 * for the status bar. It also owns the SessionLoader that opens files and streams, and the SessionExporter that writes
 * the rows to a file. A tab shows one session, but the session works the same while another tab is selected.
 *
 * It knows nothing about widgets. The window calls its functions and follows its signals. LogSessionView in the views
 * folder is the widget for a session, and SessionStore keeps sessions between runs of the program.
 */
#pragma once

#include "models/find_query.hpp"
#include "session/filter_validation.hpp"
#include "session/log_session_presentation.hpp"
#include "session/open_failure.hpp"
#include "session/session_filter.hpp"
#include "session/session_services.hpp"
#include "session/session_store.hpp"
#include "support/diagnostics_loggers.hpp"

#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_view.hpp>
#include <loglib/core/row_batch.hpp>

#include <jspdlog/jspdlog.h>

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

enum class EnumColumnsChangeReason : int;
class AnchorManager;
class AppSettings;
class HighlightRuleSet;
class LogFilterModel;
class LogModel;
class RemovedAnchors;
class RowOrderProxyModel;
class SessionExporter;
class SessionLoader;
class ThemeControl;
class RegexTemplateRegistry;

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
     * @param services The shared objects, none of which is owned. All must outlive the session.
     * @param id Identity of the session. An invalid value takes the next one.
     */
    explicit LogSession(const SessionServices &services, QObject *parent = nullptr, SessionInstanceId id = {});
    /** @brief Stops running workers, waits for them and then deletes the models. */
    ~LogSession() override;

    LogSession(const LogSession &) = delete;
    LogSession &operator=(const LogSession &) = delete;
    LogSession(LogSession &&) = delete;
    LogSession &operator=(LogSession &&) = delete;

    /**
     * @brief Tells whether this session may be closed or replaced without asking the user.
     *
     * Unsaved filters do not need a question if the source can be opened again, because the session is then saved on
     * its own. Changes in the open highlight rules editor always do, because the saved session does not contain them.
     */
    [[nodiscard]] SessionCloseDecision CloseDecision() const noexcept;

    /** @brief The preferences that this session and its view follow. */
    [[nodiscard]] AppSettings &Settings() const noexcept
    {
        return mSettings;
    }

    /** @brief The theme that this session and its view take their colors and fonts from. */
    [[nodiscard]] const ThemeControl &Theme() const noexcept
    {
        return mTheme;
    }

    /** @brief The templates that lines of text can be parsed with. */
    [[nodiscard]] const RegexTemplateRegistry &Templates() const noexcept
    {
        return mTemplates;
    }

    /**
     * @brief Collects everything that a tab title, its tooltip and the window title show about this session.
     *
     * The title of the tab is the first of these that is set: the name the user gave, the name of the opened file, the
     * name of the stream, and the name from a saved window.
     */
    [[nodiscard]] SessionPresentationSnapshot PresentationSnapshot() const;

    /**
     * @brief Whether nothing is open in this session.
     *
     * A log without a single valid row still counts as open. A tab restored without its stream does not, and neither
     * does a source that a loaded configuration names but that was not opened, even though both give the tab a name.
     */
    [[nodiscard]] bool IsBlank() const;

    /**
     * @brief Whether no log was opened here yet, or none that is still described.
     *
     * The session may have columns, filters and a source, which then come from a configuration. A stream that opens
     * here keeps them.
     */
    [[nodiscard]] bool HasNoLog() const;

    /** @brief Whether the source is a network stream, which may be running or not. */
    [[nodiscard]] bool IsNetworkStream() const noexcept;

    /** @brief Whether the session names a network stream that does not run and has no rows, so it can be started. */
    [[nodiscard]] bool CanStartListening() const;

    /** @brief Why listening failed the last time. Empty if it did not. */
    [[nodiscard]] const QString &ListenError() const noexcept
    {
        return mListenError;
    }

    void SetListenError(QString error);

    [[nodiscard]] AnchorManager *Anchors() const noexcept;

    /** @brief Removes anchors for the user in a way that can be undone. */
    [[nodiscard]] RemovedAnchors *AnchorRemovals() const noexcept
    {
        return mAnchorRemovals;
    }

    [[nodiscard]] HighlightRuleSet *Highlights() const noexcept;
    [[nodiscard]] LogModel *Model() const noexcept;
    /** @brief The proxy between the model and the filter, which can show the newest rows first. */
    [[nodiscard]] RowOrderProxyModel *RowOrderProxy() const noexcept;
    /** @brief The model that the table shows, with the filters and the sort applied. */
    [[nodiscard]] LogFilterModel *FilterProxy() const noexcept;

    /** @brief Opens files and streams in this session. */
    [[nodiscard]] SessionLoader *Loader() const noexcept
    {
        return mLoader;
    }

    /** @brief Writes the rows of this session to a file. */
    [[nodiscard]] SessionExporter *Exporter() const noexcept
    {
        return mExporter;
    }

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

    /** @brief When to apply the sort of a configuration. */
    enum class SortTime
    {
        Now,
        /** @brief Once all rows are there. Sorting once at the end is much faster. */
        AfterLoading,
    };

    /**
     * @brief Replaces the columns and the whole view with those of a configuration, and emits configurationApplied.
     *
     * It ignores the source of the configuration, because only SessionLoader opens sources. The session counts as saved
     * afterwards.
     *
     * @param path Where the configuration is saved, for messages.
     */
    void ApplyConfiguration(loglib::LogConfiguration configuration, const QString &path, SortTime sortTime);

    /**
     * @brief Applies the sort of the last configuration if it still waits for the rows.
     *
     * If the user sorted the table in the meantime, that sort stays.
     */
    void ApplyWaitingSort();

    /** @brief Makes this session empty, as if it had just been created. Only its identity stays. */
    void Clear();

    /**
     * @brief Forgets the source and everything that belongs to its rows. The columns and the sort stay.
     *
     * SessionLoader calls it after it removed the rows. Use SessionLoader::ResetForNewSource instead.
     */
    void ForgetSource();

    /**
     * @brief Forgets everything that belongs to the rows. The source, the columns and the whole view stay, and the
     * filters are applied to the next rows.
     *
     * SessionLoader calls it after it removed the rows.
     */
    void ForgetRows();

    /**
     * @brief The logs that were opened together into this tab, each with its files. Empty if nothing is to be offered.
     *
     * While it is not empty, the tab offers to open each log in a tab of its own.
     */
    [[nodiscard]] const std::vector<QStringList> &MergedLogs() const noexcept
    {
        return mMergedLogs;
    }

    /** @brief Offers separate tabs for these logs. */
    void SetMergedLogs(std::vector<QStringList> logs);

    /** @brief Ends the offer, for example because the user did something that opening the logs again would lose. */
    void DismissMergedLogs();

    /** @brief Takes the logs that were not opened out of the offer. It ends if fewer than two are left. */
    void KeepOpenedMergedLogs();

    /**
     * @brief Whether the tab has a filter, sort, anchor, highlight rule, name or column that clearing it would lose.
     */
    [[nodiscard]] bool HasViewToLose() const;

    /** @brief The logs of the last attempt that could not be opened. */
    [[nodiscard]] const std::vector<OpenFailure> &OpenFailures() const noexcept
    {
        return mOpenFailures;
    }

    /** @brief Adds failures and emits openFailuresChanged once, because a screen reader speaks each change. */
    void AddOpenFailures(std::vector<OpenFailure> failures);

    /** @brief Forgets the failures, because something else is opened, the tab is cleared or the user read them. */
    void ClearOpenFailures();

    /** @brief The filters of the Filters menu by their id. FilterOrder has their order. */
    [[nodiscard]] const std::unordered_map<std::string, SessionFilter> &Filters() const noexcept
    {
        return mFilters;
    }

    [[nodiscard]] const std::vector<std::string> &FilterOrder() const noexcept
    {
        return mFilterOrder;
    }

    /**
     * @brief Adds a filter to the Filters menu, or replaces the one with the same id. A replaced filter moves to the
     * end. The filter is switched on.
     *
     * Like the other functions that change the filters, it compiles and applies them, marks the session as changed and
     * emits filtersChanged.
     */
    void SetFilter(const std::string &id, SessionFilter filter);

    /** @brief Removes one filter of the Filters menu. An unknown id removes nothing. */
    void RemoveFilter(const std::string &id);

    /**
     * @brief Switches one filter of the Filters menu on or off.
     *
     * A filter that is off stays in the menu and is saved, but it hides nothing and the advanced editor does not show
     * it.
     */
    void SetFilterEnabled(const std::string &id, bool enabled);

    [[nodiscard]] bool IsFilterEnabled(const std::string &id) const
    {
        return !mDisabledFilters.contains(id);
    }

    /**
     * @brief Whether the expression has parts that the Filters menu cannot list, such as an Or. Only the advanced
     * editor shows them.
     */
    [[nodiscard]] bool HasAdvancedConditions() const;

    /** @brief Removes those parts. The filters of the Filters menu stay. */
    void RemoveAdvancedConditions();

    /** @brief Removes every filter, also the ones that only the advanced editor can show. */
    void ClearFilters();

    /** @brief Like ClearFilters, but does not count as a change by the user. */
    void ResetFilters();

    /**
     * @brief Replaces every filter with an expression from the advanced editor.
     *
     * The conditions that the filter editor can show go to the Filters menu, negated ones as filters that hide their
     * matches. The rest of the expression is kept as it is. Filters that are switched off stay, because the editor did
     * not show them.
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

    /**
     * @brief The configuration of this session as it is saved: the columns, the updated view and the source.
     *
     * The source also names the files that are not loaded yet.
     */
    [[nodiscard]] loglib::LogConfiguration BuildConfiguration();

    /**
     * @brief Saves this session in the SessionStore, so that it can be opened again.
     *
     * A tab that is still being restored is left as it was saved, because it has less than that. A failure marks the
     * session as not saved, so that a later try writes it.
     *
     * @return False if saving failed. True if it was saved, or if there is nothing to save.
     */
    [[nodiscard]] bool SaveSnapshot(SessionStore::Listing listing);

    /**
     * @brief Like SaveSnapshot, but writes only if the store does not have the latest state.
     */
    [[nodiscard]] bool SaveChanges(SessionStore::Listing listing);

    /**
     * @brief Records that the saved session is out of date and emits savedStateChanged.
     *
     * @param listing MoveToTop also asks the next save to move the entry in Recent Sessions.
     */
    void MarkUnsaved(SessionStore::Listing listing = SessionStore::Listing::Unchanged);

    /** @brief Whether something changed since the session was saved. This is not the mark for unsaved filters. */
    [[nodiscard]] bool HasChangesToSave() const noexcept
    {
        return mHasChangesToSave;
    }

    /** @brief What the next save has to do with the place in Recent Sessions. */
    [[nodiscard]] SessionStore::Listing DueListing() const noexcept
    {
        return mIsListingDue ? SessionStore::Listing::MoveToTop : SessionStore::Listing::Unchanged;
    }

    /** @brief Whether the source can be opened again, so that the session can be saved. */
    [[nodiscard]] bool CanBeSaved() const noexcept;

    /** @brief Whether only the columns are worth saving, because standard input cannot be read again. */
    [[nodiscard]] bool SavesColumnsOnly() const noexcept;

    /**
     * @brief Saves this session or its columns to a file.
     *
     * After the whole session was saved, it has no unsaved changes.
     *
     * @throws std::exception if the file cannot be written.
     */
    void SaveToFile(const QString &path, loglib::SaveScope scope);

    /** @brief Whether this session follows a file, will do so after its rotated files, or did so until it stopped. */
    [[nodiscard]] bool IsFileTail() const noexcept;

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

    /** @brief Sets the title for a tab without a source, such as one of a saved window that read standard input. */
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
     * @brief Sets whether the last file of the source is followed, now or when the session is opened again.
     *
     * Does nothing when the source is not a set of files.
     */
    void SetFollowsFile(bool follows);

    /**
     * @brief Takes over the preference to follow rotated siblings after the user changed it.
     *
     * This also ends the opt-out from the command line, because the user made a newer choice. The session calls it when
     * the preference changes. Call it for a choice that does not change the preference, but differs from this session.
     */
    void ApplyRotationHistoryPreference(bool enabled);

    /** @brief Pauses or resumes the running stream. Does nothing when there is none. */
    void SetPaused(bool paused);

    /**
     * @brief Keeps the rows of a running live tail as they are until ReleaseRows. Use a StreamPauseScope for this.
     *
     * @return The value for ReleaseRows, or nothing if no live tail runs.
     */
    [[nodiscard]] std::optional<std::uint64_t> HoldRows();

    /** @brief Ends a hold, so that the rows that waited reach the table. Does nothing if the stream is another one. */
    void ReleaseRows(std::uint64_t hold);

    /** @brief Whether the rows of a live tail are held for an export. */
    [[nodiscard]] bool AreRowsHeld() const;

    /**
     * @brief Ends the running stream and keeps the rows it delivered. Does nothing when there is none.
     *
     * This cancels a running export, because the last rows of the stream would change what it reads.
     */
    void StopStreaming();

    /** @brief Shows errors in the parse errors dock, by emitting errorsReported. No errors show nothing. */
    void ReportErrors(const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source = {});

    /** @brief Reports that a file could not be followed. */
    void ReportFailedTail(const QString &path, const std::exception &error);

    /** @brief Keeps why the program could not listen on the address of this session as ListenError. */
    void ReportFailedListener(const QString &address, const QString &reason);

    /** @brief Shows a message in the status bar, by emitting statusMessage. */
    void ShowStatus(const QString &message);

    /** @brief Shows a warning dialog, by emitting failed. */
    void ShowFailure(const QString &title, const QString &message);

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

    /** @brief What the find bar contained when this tab was last selected. */
    [[nodiscard]] const FindQuery &LastFindQuery() const noexcept
    {
        return mFindQuery;
    }

    /** @brief Stores the query of the find bar, so it returns with the tab. */
    void SetLastFindQuery(FindQuery query) noexcept;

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

    /** @brief Whether the command line turned off following rotated siblings, whatever the preference says. */
    [[nodiscard]] bool DisableRotationHistoryOverride() const noexcept
    {
        return mDisableRotationHistoryOverride;
    }

    void SetDisableRotationHistoryOverride(bool disable);

    /** @brief The id of the saved session of this tab. Empty until it is saved for the first time. */
    [[nodiscard]] const QString &SessionId() const noexcept
    {
        return mSaved.Id();
    }

    /** @brief Saves this session under the id of the handle from now on. */
    void SetSavedSession(SavedSession saved);

    /** @brief Leaves the saved session as it is, because this tab now shows something else. */
    void ForgetSavedSession();

    /**
     * @brief Gives the handle away, so that the session stays saved after its tab is gone.
     */
    [[nodiscard]] SavedSession TakeSavedSession() noexcept
    {
        return std::move(mSaved);
    }

    /** @brief Marks the tab as one of a saved window whose source is not loaded yet. */
    void BeginRestore() noexcept
    {
        mIsRestoring = true;
    }

    /**
     * @brief Ends the restore as soon as nothing loads any more, and emits restoreSettled then.
     *
     * Call it after the source was opened.
     */
    void AwaitRestore();

    /** @brief Ends the restore now, for a tab that has nothing to load. */
    void EndRestore();

    [[nodiscard]] bool IsRestoring() const noexcept
    {
        return mIsRestoring;
    }

    /** @brief Whether the preference and the command line allow to look for rotated siblings of a file. */
    [[nodiscard]] bool ShouldAutoDetectRotationHistory() const;

    /** @brief Like ShouldAutoDetectRotationHistory, but the source of this session can also turn it off. */
    [[nodiscard]] bool EffectiveAutoDetectRotationHistory() const;

    /** @brief Returns how much a network stream lost because it was read too slowly. It is 0 for any other source. */
    [[nodiscard]] std::size_t NetworkDroppedBytes() const;

    /** @brief Tells the user why NetworkDroppedBytes is not 0. */
    [[nodiscard]] static QString NetworkDropExplanation();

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

    /** @brief How many matching rows are kept to tell the position of the current match. */
    static constexpr int MAX_FIND_MATCH_COUNT = 10000;

    /** @brief The result of one search, kept so that stepping through the matches does not search again. */
    struct FindMatchCache
    {
        FindQuery query;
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

    /** @brief Keeps the result of a search and returns the kept one. */
    const FindMatchCache &SetFindMatchCache(FindMatchCache cache) noexcept;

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

    /** @brief Forgets the counts, the status and the name of the last source, before another one opens. */
    void ResetStreamingCountersAndFileName();

    /** @brief Resets the counts for a new stream and follows its new rows. The name of the source stays. */
    void ResetStreamingProgress();

    /** @brief Identifies this session while the program runs. The id of the saved session is SessionId. */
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

    /**
     * @brief Something that the program saves changed: the view, the columns, the source or the name of the tab. New
     * rows do not count.
     */
    void savedStateChanged();

    /** @brief The tab of a saved window has loaded its source, or cannot. */
    void restoreSettled();

    /** @brief The rows of a live tail can change again after a hold. The ones that waited are in the table. */
    void rowsReleased();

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

    /**
     * @brief Errors have to be shown in the parse errors dock.
     *
     * @param title Heading of the errors.
     * @param source Path of the file whose lines the errors name, or empty.
     */
    void errorsReported(const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source);

    /** @brief MergedLogs changed. */
    void mergedLogsChanged();

    /** @brief OpenFailures changed. */
    void openFailuresChanged();

    /** @brief Clear emptied the session, so what a view kept about its columns no longer applies. */
    void cleared();

    /** @brief A message has to be shown in the status bar. */
    void statusMessage(const QString &message);

    /** @brief Asks for a dialog about something that did not work. */
    void failed(const QString &title, const QString &message);

    /**
     * @brief The columns and the view of a configuration are in place.
     */
    void configurationApplied();

    /** @brief The session itself changed the sort of the rows, so the header of the table has to follow. */
    void sortRestored();

    /** @brief The direction of the rows is set again, so the table has to look for new rows at the matching end. */
    void displayOrderApplied();

private:
    /** @brief Follows the model, so that the state of the session is right whether or not a tab shows it. */
    void ConnectModel();

    /** @brief Follows the preferences. */
    void ConnectSettings();

    /** @brief Shows the newest row at the end that the user prefers for this kind of source. */
    void ApplyDisplayOrder();

    /** @brief Takes over the number of rows, and notices the first rows of a live stream. */
    void OnLineCountChanged(qsizetype count);

    /** @brief Keeps the enumeration filters and the sort in step with a dictionary that changed. */
    void OnEnumColumnsChanged(EnumColumnsChangeReason reason, int columnIndex);

    /** @brief Adds a filter to the ones the Filters menu lists, under a new id. */
    void AppendFilter(SessionFilter filter, bool enabled = true);

    /** @brief Removes a filter from the ones the Filters menu lists. */
    void EraseFilter(const std::string &id);

    /** @brief The source with the files that are not loaded yet. The session needs one. */
    [[nodiscard]] loglib::SourceDescriptor SourceWithWaitingFiles() const;

    /** @brief Ends the restore if nothing loads any more. */
    void CheckRestore();

    /** @brief Builds the expression of the view from the filters and the given other parts, and applies it. */
    void InstallExpression(std::vector<loglib::FilterExpression> advanced);

    /** @brief Compiles the expression of the view for the current columns and hands it to the filter model. */
    void CompileExpression();

    AppSettings &mSettings;

    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    const ThemeControl &mTheme;
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    const RegexTemplateRegistry &mTemplates;
    /** @brief Saves the session. Not owned. */
    // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
    SessionStore &mStore;

    // The models refer to each other, so the destructor deletes them in the reverse order.
    AnchorManager *mAnchors = nullptr;
    HighlightRuleSet *mHighlights = nullptr;
    LogModel *mModel = nullptr;
    RowOrderProxyModel *mRowOrderProxyModel = nullptr;
    LogFilterModel *mSortFilterProxyModel = nullptr;
    RemovedAnchors *mAnchorRemovals = nullptr;
    SessionExporter *mExporter = nullptr;
    SessionLoader *mLoader = nullptr;

    bool mFiltersDirty = false;
    std::vector<QStringList> mMergedLogs;

    /** @brief Ends the offer of separate tabs on the changes that no function of this class makes. */
    void ConnectMergedLogs();

    // The sort of the last configuration is applied after its files are loaded.
    bool mSortWaits = false;

    // The filters of the Filters menu by id, and the order in which it lists them.
    std::unordered_map<std::string, SessionFilter> mFilters;
    std::vector<std::string> mFilterOrder;
    // The ones that are switched off.
    std::unordered_set<std::string> mDisabledFilters;

    // Set while the filter follows a dictionary, so that a nested signal does not see a half-updated filter.
    bool mApplyingEnumRebuild = false;
    // The filter was compiled while one of its columns did not exist, so it has to be compiled again for new columns.
    bool mFilterMissesColumns = false;
    bool mFollowsNewest = true;

    Mode mMode = Mode::Idle;
    Mode mLastTerminalMode = Mode::Idle;

    qsizetype mStreamingLineCount = 0;
    qsizetype mStreamingErrorCount = 0;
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

    SessionParseErrorLog mParseErrorLog;
    SessionPendingPresentation mPendingPresentation;
    FindQuery mFindQuery;
    std::optional<HighlightRulesEditorDraft> mHighlightEditorDraft;
    SessionHistogramState mHistogramState;
    SessionRecordDetailPin mRecordDetailPin;
    SessionAnchorsSelection mAnchorsSelection;

    bool mDisableRotationHistoryOverride = false;

    QString mListenError;

    std::vector<OpenFailure> mOpenFailures;

    SavedSession mSaved;
    bool mHasChangesToSave = false;
    /** @brief A save that should have moved the entry in Recent Sessions failed. */
    bool mIsListingDue = false;
    bool mIsRestoring = false;

    std::optional<FindMatchCache> mFindMatchCache;

    QElapsedTimer mLiveTailElapsedTimer;

    SessionInstanceId mInstanceId;
    jspdlog::json_logger mAppLogger;
    jspdlog::json_logger mLogger;
};
