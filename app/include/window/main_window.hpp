#pragma once

#include "dialogs/network_stream_dialog.hpp"
#include "dialogs/preferences_editor.hpp"
#include "models/anchor_manager.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/live_stream.hpp"
#include "session/log_session.hpp"
#include "session/workspace_persistence.hpp"
#include "support/diagnostics_loggers.hpp"
#include "support/scoped_connections.hpp"
#include "support/time_zones.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/overview_rail_widget.hpp"
#include "window/window_services.hpp"

#include <jspdlog/jspdlog.h>

#include <QUuid>

#include <loglib/config/log_configuration.hpp>
#include <loglib/support/theme.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QLabel>
#include <QList>
#include <QMainWindow>
#include <QMimeData>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

QT_BEGIN_NAMESPACE
namespace Ui
{
class MainWindow;
}
class QLineEdit;
class QMenu;
class QTabWidget;
QT_END_NAMESPACE

class ColumnMenus;
class ExportActions;
class HighlightRulesDialog;
class RowActions;
class WindowDocks;
class FilterController;
class MainToolbar;
class ProgressPresenter;
class StatusPanel;
class FindController;
class StreamControls;
class ThemedIcons;
class SessionHistoryManager;
class ThemeControl;
class RegexTemplateRegistry;
class RegexTemplatesEditor;
class HighlightRuleSet;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    /** @brief Alias for the session mode owned by `LogSession`. */
    using SessionMode = LogSession::Mode;

    /**
     * @brief Selects how `OpenLogs` interacts with the
     * current state. `Append` queues new files onto the active
     * static session without clobbering its filters / sort / rows.
     * `Replace` resets the model, clears filters, and drops the
     * source descriptor first. Live-tail / network sessions are
     * single-source and always behave as `Replace`.
     */
    enum class OpenMode
    {
        Append,
        Replace,
    };

    /**
     * @brief Chooses whether the constructor applies persisted window chrome.
     *
     * `FromSettings` restores saved geometry and dock state after
     * docks and toolbars exist. `Deferred` leaves that to
     * `RestoreWindowChrome` or `ApplyWorkspaceWindow` so a later restore
     * does not run `QMainWindow::restoreState` twice.
     */
    enum class ChromeRestore
    {
        FromSettings,
        Deferred,
    };

    /**
     * @brief Outcome of `DispatchMixedOpenInput`. Lets callers attach
     * entry-point-specific tails (e.g. the CLI `AppliedConfigOnly`
     * status-bar hint) based on which branch the dispatcher took.
     */
    enum class MixedInputDispatch
    {
        /**
         * @brief No configs in the input -- streamed with
         * `OpenLogs` in the caller's `OpenMode`.
         */
        QueuedLogsOnly,
        /**
         * @brief One config, no logs -- applied to the open rows, which stay.
         */
        AppliedConfigOnly,
        /**
         * @brief One saved session, no logs. Its log files were opened with it.
         */
        OpenedSession,
        /**
         * @brief One config + N logs -- both replace what the tab shows, so the
         * columns, filters and sort of the config apply to the logs.
         */
        AppliedConfigThenLogs,
        /**
         * @brief Two or more configs -- rejected with a warning dialog and
         * no state mutated.
         */
        RejectedMultiConfig,
        /**
         * @brief One config, no logs, while the session streams. The parser was set up for the current columns, so the
         * config was not applied.
         */
        RejectedConfigWhileStreaming,
        /**
         * @brief The user kept the current session when asked about its unsaved changes. Nothing was opened.
         */
        Cancelled,
    };

    /**
     * @brief Full result of `DispatchMixedOpenInput`. `appliedConfigPath`
     * is non-empty iff `outcome` is `AppliedConfigOnly` or
     * `AppliedConfigThenLogs`. Threading the chosen path back to
     * the caller lets user-facing status messages name the actual
     * configuration argument (not `files.front()`, which silently
     * lies when the config is not the first positional).
     */
    struct MixedInputResult
    {
        MixedInputDispatch outcome = MixedInputDispatch::QueuedLogsOnly;
        QString appliedConfigPath;
    };

    /**
     * @brief Creates a window with one empty tab.
     * @param services What this window shares with the others. The windows that it opens get the same.
     * @param chromeRestore Whether to restore the size and the docks of the last window at once. The start of the
     * program defers it until the tabs exist.
     */
    explicit MainWindow(
        WindowServices services, ChromeRestore chromeRestore = ChromeRestore::FromSettings, QWidget *parent = nullptr
    );

    ~MainWindow();

    /// The zone in which this window and its sessions show times.
    [[nodiscard]] const loglib::TimeZoneContext &TimeZone() const noexcept
    {
        return mTimeZone;
    }

    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;

    /**
     * @brief Restore the auto-saved session at @p jsonPath. Same logic as
     * the Recent Sessions reopen path, but starts from a JSON path
     * so it can run before any menu wiring (used by `main()`'s
     * restore-on-launch flow).
     *
     * `mAutoSaveUuid` is pinned only when the stem parses as a
     * `QUuid` AND @p jsonPath lives in `SessionHistoryManager::SessionsDir()`.
     * For external / non-uuid JSONs the configuration loads but the
     * pin is skipped: pinning would let the next AutoSave write a
     * managed copy under that stem and silently fork the user's
     * original file. External JSONs stay read-only in place; the
     * next save mints a fresh uuid.
     * @param jsonPath The `jsonPath` value.
     */
    void RestoreLastSessionFromPath(const QString &jsonPath);

    /**
     * @brief Open CLI-provided file paths. Behaves like `OpenFiles` but
     * bypasses the dialog; used by `main()` after parsing argv and
     * by the single-instance forward handler. Always Append mode
     * so pre-loaded configuration filters survive into the new
     * session.
     * @param files The file paths to process.
     */
    void OpenFilesForCli(const QStringList &files);

    /**
     * @brief Set this window's CLI rotation-history opt-out. It overrides
     * global and session preferences until the user toggles the
     * corresponding Settings action.
     * @param disable The `disable` value.
     */
    void SetRotationHistoryLaunchOverride(bool disable);

    /**
     * @brief Test-only reader for this window's CLI opt-out.
     * @return The result described above.
     */
    [[nodiscard]] bool RotationHistoryLaunchOverrideForTest() const noexcept
    {
        return mSession->DisableRotationHistoryOverride();
    }

    /**
     * @brief Test-only entry to the rotation-history Settings handler.
     * @param enabled The new enabled state.
     */
    void SimulateRotationHistoryMenuToggleForTest(bool enabled)
    {
        OnRotationHistoryPrefToggled(enabled);
    }

    /**
     * @brief Open a live-tail session over the process's standard input.
     * The CLI parses `-` / `--stdin` in argv and routes here via
     * `main()`. Session shape mirrors `OpenNetworkStream` (live-
     * tail, `Kind::Stdin`, excluded from Recent Sessions): stdin is
     * one-shot per process, so there's nothing to reopen on restart.
     * It returns at once; the format is detected when the first bytes
     * arrive.
     */
    void OpenStdinStream();

    /**
     * @brief The auto-save uuid pinned to this window, or empty if none.
     * Used by `main()`'s `aboutToQuit` snapshot.
     * @return The result described above.
     */
    [[nodiscard]] QString ActiveSessionUuid() const noexcept
    {
        return mSession->AutoSaveUuid();
    }

    /**
     * @brief Returns the session hosted by the active tab.
     *
     * The returned pointer is non-owning and valid only while its tab remains
     * hosted. Resolve it when handling an action; asynchronous work must retain
     * a `QPointer<LogSession>` for the originating session.
     *
     * @return The active session, non-null after construction.
     */
    [[nodiscard]] LogSession *activeSession() const noexcept
    {
        return mSession;
    }

    /**
     * @brief Returns the view hosted by the active tab.
     * @return The non-owning active view pointer, or `nullptr` during teardown.
     */
    [[nodiscard]] LogSessionView *activeSessionView() const noexcept
    {
        return mSessionView;
    }

    /**
     * @brief Returns all sessions hosted by this window in tab order.
     *
     * The pointers are non-owning and must not outlive their tabs.
     *
     * @return The currently hosted sessions.
     */
    [[nodiscard]] std::vector<LogSession *> hostedSessions() const;

    // Tab accessors used by window routing and tests.

    /**
     * @brief Returns the number of open tabs.
     * @return The tab count, or zero before tab setup or during teardown.
     */
    [[nodiscard]] int TabCount() const noexcept;

    /**
     * @brief Returns the active tab index.
     * @return The current index, or `-1` when the tab widget is unavailable.
     */
    [[nodiscard]] int ActiveTabIndex() const noexcept;

    /**
     * @brief Exposes the central tab widget for tests.
     * @return The non-owning tab-widget pointer, or `nullptr` outside its lifetime.
     */
    [[nodiscard]] QTabWidget *TabWidgetForTest() const noexcept
    {
        return mTabWidget;
    }

    /**
     * @brief Returns the session hosted at a tab index.
     * @param index The tab index to inspect.
     * @return A non-owning session pointer, or `nullptr` when unavailable.
     */
    [[nodiscard]] LogSession *SessionAtTab(int index) const noexcept;

    /**
     * @brief Finds the tab hosting a session instance.
     * @param id The stable session instance identifier.
     * @return The current tab index, or `-1` when no tab matches.
     */
    [[nodiscard]] int TabIndexForSession(SessionInstanceId id) const noexcept;

    /**
     * @brief Returns the hosted session for a stable instance identifier.
     * @param id The session instance identifier to resolve.
     * @return The hosted session, or `nullptr` when no tab currently owns that id.
     */
    [[nodiscard]] LogSession *HostedSession(SessionInstanceId id) const noexcept;

    /**
     * @brief Returns the view hosted at a tab index.
     * @param index The tab index to inspect.
     * @return A non-owning view pointer, or `nullptr` when unavailable.
     */
    [[nodiscard]] LogSessionView *ViewAtTab(int index) const noexcept;

    /**
     * @brief Adds an empty tab through the production tab-creation path.
     * @param makeActive Whether to activate the new tab.
     * @return The new session identifier, or an invalid identifier if tab setup is unavailable.
     */
    SessionInstanceId AddNewTabForTest(bool makeActive = true);

    /**
     * @brief Applies a custom tab title through the production rename path.
     *
     * An empty or whitespace-only label restores automatic naming.
     *
     * @param index The tab index; invalid indices are ignored.
     * @param label New title, or empty to clear the override.
     */
    void RenameTabForTest(int index, const QString &label);

    /**
     * @brief Starts inline tab-title editing through the production path.
     * @param index The tab index; invalid indices are ignored.
     */
    void StartTabRenameForTest(int index);

    /**
     * @brief Activates a tab for tests.
     * @param index The tab index; invalid indices are ignored.
     */
    void ActivateTabForTest(int index);

    /**
     * @brief Closes a tab through the production close path.
     * @param index The tab index; invalid indices are ignored.
     *
     * Closing the final tab resets it to a blank one. Cancellation in the
     * close-decision prompt leaves the tab unchanged.
     */
    void CloseTabForTest(int index);

    /** @brief Gives tests the text of ClosePromptInformativeText without showing the prompt. */
    [[nodiscard]] static QString ClosePromptInformativeTextForTest(const LogSession &session);

    /** @brief Updates the window-modified marker from all hosted sessions. */
    void AggregateWindowModified();

    /**
     * @brief Collects restorable session identifiers from all hosted tabs.
     * @return Restorable UUIDs in tab order; non-restorable sessions are omitted.
     */
    [[nodiscard]] QStringList RestorableHostedSessionUuids() const;

    /** @brief Saves all tabs so that the next start of the program can restore them. Neither tabs nor docks change. */
    void SaveSessionsForRestart();

    /**
     * @brief Captures geometry, dock state, tab order, and per-tab restore metadata.
     * @return A workspace record for this window with a valid active-tab index.
     */
    [[nodiscard]] logapp::persistence::WorkspaceWindow CaptureWorkspaceWindow() const;

    /**
     * @brief Returns the stable identity used for workspace persistence and routing.
     * @return The existing UUID, or a newly generated UUID on first access.
     */
    [[nodiscard]] QString WorkspaceWindowUuid() const;

    /**
     * @brief Restores this window from persisted workspace state.
     * @param window The window record to apply.
     * @param generation Workspace generation whose session snapshots should be loaded.
     *
     * Restorable file-backed and live-tail sessions reopen from the
     * generation snapshot when present, otherwise from recents. Live-tail
     * paths reopen statically. Stream sessions become empty placeholders,
     * skipped entries remain empty, and individual tab failures do not
     * abort the remaining restore. A warning lists tabs that could not
     * be reopened. Geometry and dock state are applied after tab binding,
     * while the window is hidden when possible.
     */
    void ApplyWorkspaceWindow(const logapp::persistence::WorkspaceWindow &window, std::uint64_t generation = 0);

    /**
     * @brief Restores window geometry and dock layout of the window that was closed last.
     *
     * Must run after every dock and toolbar has its `objectName`. Empty
     * blobs leave the default tabified dock arrangement. Call before the
     * first `show()` when workspace chrome is not applied.
     */
    void RestoreWindowChrome();

    /**
     * @brief True when the active tab has no source and no rows, so an open reuses it.
     */
    [[nodiscard]] bool ActiveTabIsEmpty() const;

    /**
     * @brief Ensures a destructive open targets an empty active tab.
     *
     * A tab with a source or retained rows is preserved by creating and
     * activating a new tab; an already empty tab is reused.
     */
    void EnsureFreshActiveTab(SessionInstanceId newTabId = {});

    /**
     * @brief Applies the session close-decision model to @p closing.
     *
     * When the shared Highlight Rules editor is bound to @p closing, its
     * in-progress buffer is written into that session's draft first so
     * unsaved editor edits participate in the decision. Clean sessions
     * proceed. Restorable file-backed sessions autosave silently. Other
     * dirty sessions offer Save, Discard, and Cancel. A failed autosave
     * or explicit save keeps the session, including its autosave
     * identity, and reports an error.
     *
     * @param closing The session being closed or replaced; `nullptr` proceeds.
     * @return `true` to continue, or `false` when the user cancels or save fails.
     */
    [[nodiscard]] bool PrepareSessionClose(LogSession *closing);

    /**
     * @brief Offers Save, Discard, and Cancel for a dirty session that cannot
     * be autosaved.
     * @param closing Session identified in the prompt; must not be null.
     * @return `true` when Save succeeds or the user chooses Discard.
     */
    [[nodiscard]] bool PromptSaveDiscardCancel(LogSession *closing);

    /**
     * @brief Returns the text that tells the user what Save keeps and what is lost when a session is closed.
     *
     * It is empty for a session that can be saved without asking.
     */
    [[nodiscard]] static QString ClosePromptInformativeText(const LogSession &session);

private:
    /**
     * @brief Installs subscriptions that remain active while a tab is backgrounded.
     * @param session The hosted session; `nullptr` is ignored.
     *
     * Connections are stored on that session's `WindowTab` and are disconnected
     * before the tab is removed from the hosted registry.
     */
    void InstallPerTabPersistentConnections(LogSession *session);

    /** @brief Gives a new session the time zone and the templates of the window. */
    void PrepareSession(LogSession *session);

public:
private:
public:
    /**
     * @brief Mirror runtime session state into the configuration manager,
     * then `WriteSnapshot` through the injected history manager.
     * Reuses `mAutoSaveUuid` so a single window updates one recents
     * entry across its lifetime. Returns success when the manager is
     * null or there is no restorable source, because nothing needed
     * writing.
     *
     * When @p publishOpenWindow is true (the default), adds
     * `mAutoSaveUuid` to `openWindowsAtQuit` so a crash between
     * AutoSave and `closeEvent` still restores this window. The
     * `closeEvent` flush passes false because it immediately
     * removes the uuid again.
     *
     * Public so `main()`'s `aboutToQuit` handler can flush every
     * live window before exit. The session overload writes that
     * session without activating it or rebinding shared docks.
     * @param publishOpenWindow The `publishOpenWindow` value.
     * @return `true` when a snapshot was written or none was required.
     */
    bool AutoSaveSessionSnapshot(LogSession *session, bool publishOpenWindow);

    /**
     * @brief Test-only direct accessor for the live filter proxy. Tests
     * inspect the filtered row count and column-rank state through
     * it; production wires the proxy into `mTableView` directly.
     * @return The result described above.
     */
    [[nodiscard]] LogFilterModel *FilterModel() const
    {
        return mSortFilterProxyModel;
    }

    /**
     * @brief Returns the active session's simple filter leaves keyed by UUID.
     * @return A reference owned by the active session and invalidated with that session.
     */
    [[nodiscard]] const std::unordered_map<std::string, loglib::FilterCondition> &Filters() const;

    /**
     * @brief Owned `LogModel`; non-null after construction.
     * @return The result described above.
     */
    [[nodiscard]] LogModel *Model() const
    {
        return mModel;
    }

    /**
     * @brief Owned `AnchorManager`; non-null after construction.
     * @return The result described above.
     */
    [[nodiscard]] AnchorManager *Anchors() const noexcept
    {
        return mAnchors;
    }

    /**
     * @brief Owned `HighlightRuleSet`; non-null after construction.
     * Exposed for test inspection of the rebind signal path.
     * @return The result described above.
     */
    [[nodiscard]] HighlightRuleSet *Highlights() const noexcept
    {
        return mHighlights;
    }

#ifdef LOGAPP_BUILD_TESTING
    /**
     * @brief Test-only session-mode override so display-order tests can
     * exercise the `Static` branch without a real open flow.
     */
    enum class TestSessionMode
    {
        Idle,
        Static,
        LiveTail,
    };
    void SetSessionModeForTest(TestSessionMode mode);

    /**
     * @brief Test-only reader for the current session mode.
     * @return The result described above.
     */
    [[nodiscard]] TestSessionMode SessionModeForTest() const noexcept;

    /**
     * @brief Test-only entries to `SaveConfiguration` / `LoadConfiguration`
     * that bypass the file dialog. `scope` defaults to `Full` so
     * existing tests (written against the old single-action save)
     * keep passing; pass `SaveScope::Columns` for the
     * "Save Configuration\u2026" path.
     * @param path The path to use.
     * @param scope The persistence scope.
     */
    void SaveConfigurationToPathForTest(const QString &path, loglib::SaveScope scope = loglib::SaveScope::Full);
    void LoadConfigurationFromPathForTest(const QString &path);

    /** @brief Loads a file as File, Load Configuration or Session does, without the file dialog. */
    void LoadConfigurationOrSessionForTest(const QString &path);

    /**
     * @brief Forces the next close-decision autosave attempt to fail.
     *
     * Consumed once by `AutoSaveSessionSnapshot` after the helper
     * decides a snapshot should be written.
     *
     * @param fail Whether the next write should fail.
     */
    void SetFailNextAutoSaveForTest(bool fail = true)
    {
        mFailNextAutoSaveForTest = fail;
    }

    /**
     * @brief Test-only setter for `mCurrentSource`. Lets fixture-driven
     * tests assert the descriptor round-trips through Save Session
     * without running a real open path.
     * @param source The `source` value.
     */
    void SetCurrentSourceForTest(std::optional<loglib::SourceDescriptor> source);

    /**
     * @brief Test-only read accessor for `mCurrentSource`; lets tests
     * inspect the descriptor after an open or load.
     * @return The result described above.
     */
    [[nodiscard]] const std::optional<loglib::SourceDescriptor> &CurrentSourceForTest() const noexcept;

    /**
     * @brief Test-only accessor for the source label used by
     * `UpdateStreamingStatus`.
     * @return The result described above.
     */
    [[nodiscard]] const QString &StreamingFileNameForTest() const noexcept
    {
        return mSession->StreamingFileName();
    }

    /**
     * @brief Test-only entry to the queued static-files open path,
     * bypassing the file dialog and modifier sniff.
     * @param files The file paths to process.
     * @param mode The operation mode.
     */
    void OpenFilesForTest(const QStringList &files, OpenMode mode);

    /**
     * @brief Delivers a local-file drop into `dropEvent`.
     * @param files Local file paths placed on the mime payload.
     * @param modifiers Keyboard modifiers; `Shift` selects replace.
     */
    void DropFilesForTest(const QStringList &files, Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    /**
     * @brief Test-only entry to the mixed-input dispatcher. Returns the
     * branch the dispatcher took so tests can assert on the shape
     * without scraping the status bar.
     * @param files The file paths to process.
     * @param logMode The `logMode` value.
     * @return The result described above.
     */
    MixedInputDispatch OpenMixedFilesForTest(const QStringList &files, OpenMode logMode);

    /**
     * @brief Drive the post-dialog body of `OpenLogStream` with @p filePath.
     * Lets tests exercise the live-tail open path without a real
     * file dialog.
     * @param filePath The `filePath` value.
     */
    void OpenLogStreamForTest(const QString &filePath);

    /**
     * @brief Test-only entry to `UndoRotationExpansion`.
     */
    void UndoRotationExpansionForTest()
    {
        UndoRotationExpansion();
    }

    /**
     * @brief Test-only reader for the expansion-undo action state.
     * @return The result described above.
     */
    [[nodiscard]] bool IsUndoRotationExpansionEnabledForTest() const noexcept
    {
        return mActionUndoRotationExpansion != nullptr && mActionUndoRotationExpansion->isEnabled();
    }

    /** @brief Starts a new session as File, New Session does. */
    void NewSessionForTest()
    {
        NewSession();
    }

    /**
     * @brief Test-only forwarder to the `OpenRecentSession` private slot.
     * @param uuid The `uuid` value.
     */
    void OpenRecentSessionForTest(const QString &uuid)
    {
        OpenRecentSession(uuid);
    }

    /**
     * @brief Starts a network session from @p cfg without showing the dialog.
     * @param cfg Network stream configuration, as the dialog would return it.
     * @param maxQueueBytes Queue limit of the producer. A small value lets a test make it drop bytes.
     */
    void StartNetworkStreamForTest(const NetworkStreamDialog::Config &cfg, std::size_t maxQueueBytes);

#endif

public:
    /**
     * @brief Routes tab-strip F2 into rename and Enter/Escape on the inline editor.
     *
     * Window-scope F2 remains jump-to-anchor when the table has focus.
     *
     * @param watched Object receiving the event.
     * @param event Event being filtered.
     * @return True when the shortcut or key is consumed.
     */
    bool eventFilter(QObject *watched, QEvent *event) override;

protected:
    bool event(QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

    /**
     * @brief Re-tint every themed icon on a palette / style / theme /
     * DPR change so a Light <-> Dark flip (or a monitor move
     * between different scale factors) keeps the Lucide glyphs
     * aligned with the new `QPalette::WindowText` and rasterised
     * at the new device-pixel ratio. The companion hook in
     * `OnThemeChanged` covers application-driven theme switches;
     * this hook catches OS-level changes that bypass
     * `ThemeControl` (Windows light/dark notification arrives as
     * `QEvent::ThemeChange` and may not always be preceded by a
     * palette diff). Same idiom as `FindRecordWidget::changeEvent`.
     * @param event The event to handle.
     */
    void changeEvent(QEvent *event) override;

signals:
    /**
     * @brief Reports that the window has closed, with its tabs as they were before the sessions were detached.
     *
     * Not sent when the user cancels the close.
     */
    void windowClosed(const logapp::persistence::WorkspaceWindow &snapshot);

    /** @brief Reports a window that was opened from this one, before it is shown. */
    void windowOpened(MainWindow *window);

private slots:
    /**
     * @brief Discard the current session and return to an empty view.
     * Bound to `actionNewSession` (Ctrl+N).
     */
    void NewSession();
    /**
     * @brief Spawn a new top-level `MainWindow` sharing this manager.
     * Heap-allocated with `Qt::WA_DeleteOnClose`. No-op in
     * no-history mode.
     */
    void NewWindow();
    /**
     * @brief Rebuild the `File -> Recent Sessions` submenu from the
     * manager's live list. Connected to `aboutToShow` so we never
     * paint stale entries.
     */
    void RebuildRecentSessionsMenu();
    /**
     * @brief Reopen the recents entry @p uuid. It opens in
     * the active tab if that is empty, and in a new one otherwise.
     * Further edits update that recents entry instead of adding a
     * new one.
     * @param uuid The `uuid` value.
     */
    void OpenRecentSession(const QString &uuid);

    /**
     * @brief Loads a session JSON into the active tab without mutating Recent Sessions on failure.
     * @param uuid Session UUID to pin after a successful load.
     * @param jsonPath Path of the JSON snapshot to load.
     * @param informIfNonFile Whether non-file sources show a dialog.
     */
    void OpenSessionFromJson(const QString &uuid, const QString &jsonPath, bool informIfNonFile);

    /**
     * @brief Reloads a saved session onto the already-selected hosted tab.
     *
     * Unlike `OpenParsedSession`, this does not allocate a replacement
     * tab or run `NewSession()`. JSON and apply failures return a
     * user-visible message and leave the tab empty.
     *
     * @param uuid Session UUID to pin after a successful load.
     * @param jsonPath Snapshot path to read.
     * @param wasLiveTail Whether to follow the file of the session again. Such a session gets no UUID.
     * @return An empty string on success, otherwise a diagnostic.
     */
    [[nodiscard]] QString RestoreHostedTabFromJson(const QString &uuid, const QString &jsonPath, bool wasLiveTail);

    /**
     * @brief Applies a parsed session configuration to the active tab.
     * @param uuid Session UUID to pin after a successful load. Empty for a file that is not one of the saved Recent
     * Sessions.
     * @param parsed Configuration to apply; consumed.
     * @param informIfNonFile Whether non-file sources show a dialog.
     * @param configPath The file the configuration was read from, named in any configuration warning.
     */
    void OpenParsedSession(
        const QString &uuid, loglib::LogConfiguration parsed, bool informIfNonFile, const QString &configPath
    );

    /**
     * @brief Opens a session file together with the log files it names.
     *
     * A busy tab is kept and the session gets a new one, unless logMode is Replace.
     *
     * @return How it ended, or an empty value if there is nothing to open: the file names no log files, cannot be
     * read, or names the files that this tab shows already. The caller then applies it as a configuration.
     */
    [[nodiscard]] std::optional<MixedInputDispatch> OpenSessionWithItsLogs(const QString &path, OpenMode logMode);

    /**
     * @brief Asks before files on another computer are opened because a session file names them.
     * @return True if there are no such files or the user agreed.
     */
    [[nodiscard]] bool ConfirmNetworkFiles(const loglib::SourceDescriptor &source);

    /**
     * @brief Opens a saved session in place of what the active tab shows. The caller asks about unsaved changes first.
     *
     * @param path Where the session is saved, for messages.
     * @param uuid The id of the session in the history, or empty.
     * @param informIfNonFile Whether to explain that a stream cannot be opened again.
     */
    void ReplaceTabWithSession(
        loglib::LogConfiguration session, const QString &path, const QString &uuid, bool informIfNonFile
    );

    void OpenFiles();
    void OpenLogStream();
    /** @brief Asks for the settings of a network stream and opens it. */
    void OpenNetworkStream();
    /**
     * @brief Opens a network stream in the active tab, or in a new one if it has content.
     * @param cfg What the network stream dialog returned.
     * @param maxQueueBytes Overrides the producer's queue limit. Empty keeps the producer's default.
     */
    void StartNetworkStream(const NetworkStreamDialog::Config &cfg, std::optional<std::size_t> maxQueueBytes);

    /**
     * @brief "Save Configuration\u2026" -- writes the portable
     * columns-only slice.
     */
    void SaveConfiguration();
    /**
     * @brief "Save Session\u2026" -- writes columns + filters + sort + source.
     * @return `true` when a session file was written.
     */
    bool SaveSession();
    /**
     * @brief Loads either shape; missing session fields default to inert
     * values.
     */
    void LoadConfiguration();

    /**
     * @brief Replaces the active tab with a configuration or session file, after asking about unsaved changes.
     *
     * The log files of a session are opened with it. A file that cannot be read leaves the tab as it is.
     */
    void LoadConfigurationOrSession(const QString &path);

    /**
     * @brief Applies and clears UI work queued while this session was backgrounded.
     * @param session The session that just became selected; `nullptr` is ignored.
     */
    void ApplyPendingPresentation(LogSession *session);
    /**
     * @brief Rebuild the `View` menu on each `aboutToShow`. Each column
     * gets a checkable action that toggles `Column::visible`.
     * Always reachable, so it can restore visibility when every
     * header section is hidden.
     */
    void RebuildViewMenu();

private:
    /**
     * @brief Updates shell aliases for the active session and optional view.
     * @param session The non-null session whose models become active aliases.
     * @param view The view whose widgets become active aliases, or `nullptr` before view construction.
     *
     * This function does not alter scoped connections.
     */
    void SetActiveSessionAliases(LogSession *session, LogSessionView *view) noexcept;

    /**
     * @brief Installs all subscriptions scoped to the active session and view.
     *
     * Connections are retained in `mSessionConnections` for atomic removal on
     * tab switches and teardown. Window-scoped subscriptions are excluded.
     */
    void InstallActiveSessionConnections();

    // Tab lifecycle.

    /**
     * @brief Creates and appends an empty session tab.
     * @param makeActive Whether to activate the new tab.
     * @return The new session identifier, or an invalid identifier if the tab widget is unavailable.
     */
    SessionInstanceId AddNewTab(bool makeActive = true, SessionInstanceId id = {});

    /**
     * @brief Closes a tab and schedules its session and view for deletion.
     * @param index The tab index; invalid indices are ignored.
     *
     * Persistent connections are disconnected and the tab is unhosted before
     * workers are drained so queued completions cannot start the next file or
     * mix another session's model aliases with a surviving view. Sibling tabs
     * are left running. The final tab is reset to a blank one instead, so the
     * window stays open. A cancelled dirty-session prompt leaves the tab and
     * its workers unchanged.
     */
    void CloseTabAtIndex(int index);

    /**
     * @brief Rebinds session-scoped state after the active tab changes.
     * @param newIndex The newly active tab index.
     *
     * Invalid, suppressed, or same-session notifications are ignored.
     */
    void OnActiveTabChanged(int newIndex);

    /**
     * @brief Refreshes the label and tooltip for a session's tab.
     * @param session The hosted session; missing sessions are ignored.
     */
    void RefreshTabChrome(const LogSession *session);

    /**
     * @brief Hides the tab strip while the only tab is blank, and shows it otherwise.
     *
     * The label of a blank tab would tell the user nothing.
     * The strip stays visible while a tab is being renamed, because the editor sits on top of it.
     */
    void UpdateTabStripVisibility();

    /**
     * @brief Returns whether the window holds a single tab with nothing open, no name and no unsaved changes.
     */
    [[nodiscard]] bool OnlyTabIsBlank() const;

    /**
     * @brief Starts inline editing of a tab title.
     *
     * The editor seeds from the custom title when one is set, otherwise
     * the current automatic label. `F2` on a focused tab strip and the
     * tab context menu both call this. An empty committed value restores
     * automatic naming.
     *
     * @param index Tab index to rename; invalid indices are ignored.
     */
    void StartTabRename(int index);

    /**
     * @brief Closes the inline tab-title editor.
     * @param commit Whether to apply the editor text as a custom title.
     */
    void FinishTabRename(bool commit);

    /**
     * @brief Stores a trimmed custom tab title, or clears the override.
     * @param index Tab index to update; invalid indices are ignored.
     * @param label New title, or empty / whitespace to restore automatic naming.
     */
    void ApplyCustomTabLabel(int index, QString label);

    /** @brief Suppresses tab-change handling while tab records are inconsistent. */
    struct SuppressActiveTabChangeScope
    {
        /**
         * @brief Enables suppression for the scope lifetime.
         * @param owner The window whose suppression state is managed.
         */
        explicit SuppressActiveTabChangeScope(MainWindow &owner) noexcept
            : mOwner(owner), mPrevious(owner.mSuppressActiveTabChange)
        {
            mOwner.mSuppressActiveTabChange = true;
        }
        ~SuppressActiveTabChangeScope()
        {
            mOwner.mSuppressActiveTabChange = mPrevious;
        }
        SuppressActiveTabChangeScope(const SuppressActiveTabChangeScope &) = delete;
        SuppressActiveTabChangeScope &operator=(const SuppressActiveTabChangeScope &) = delete;
        SuppressActiveTabChangeScope(SuppressActiveTabChangeScope &&) = delete;
        SuppressActiveTabChangeScope &operator=(SuppressActiveTabChangeScope &&) = delete;

    private:
        MainWindow &mOwner;
        bool mPrevious;
    };

    /**
     * @brief Opens files that were dropped, chosen or named on the command line. They may include a configuration.
     *
     * - Only logs are opened in the active tab, as the mode says.
     * - A configuration alone applies to the open rows. It is refused while the tab still reads its log.
     * - A saved session alone is opened with its log files.
     * - A configuration with logs replaces what the tab shows, whatever the mode is.
     * - Two or more configurations are refused with a warning.
     *
     * @param files The paths. They do not have to be in any order.
     * @param logMode What happens to the open rows if there are only logs.
     * @return What was done. It names the configuration that was applied, which is not always the first file.
     */
    MixedInputResult DispatchMixedOpenInput(const QStringList &files, OpenMode logMode);

    /**
     * @brief Opens a live source and shows it, in the active tab or in a new one.
     *
     * @param reusesTab Whether the active tab has nothing to lose.
     * @param open Opens the source with the logger of its session. It throws if that fails.
     * @param errorTitle Heading of the error if it fails.
     * @param errorText Text of the error. The reason is added after it.
     * @return Whether the source could be opened.
     */
    bool OpenLiveStream(
        bool reusesTab,
        const std::function<LiveStream(const jspdlog::json_logger &)> &open,
        const QString &errorTitle,
        const QString &errorText
    );

    /**
     * @brief Opens logs in the active tab. Asks about unsaved changes if they replace what is open.
     *
     * @return False if the user kept the current session.
     */
    bool OpenLogs(const QStringList &files, OpenMode mode);

    /** @brief Shows a warning about a session, now or when its tab is selected. */
    void ShowFailure(LogSession *session, const QString &title, const QString &message);

    /**
     * @brief Reopen the original inputs without rotation expansion.
     */
    void UndoRotationExpansion();

    /** @brief Makes the menu entries for rotated files match the active session. */
    void SyncRotationHistoryActions();

    /**
     * @brief Saves the preference and applies it to every tab of this window.
     * @param enabled The new enabled state.
     */
    void OnRotationHistoryPrefToggled(bool enabled);

    /**
     * @brief Mirrors session state and writes the configuration slice
     * selected by @p scope.
     * @param path The destination path.
     * @param scope The persistence scope.
     * @throws std::exception When the configuration cannot be written.
     */
    void DoSaveConfiguration(const QString &path, loglib::SaveScope scope);

    /** @brief Reads a configuration or a saved session. Shows a warning and returns nullopt if that fails. */
    [[nodiscard]] std::optional<loglib::LogConfiguration> ReadConfiguration(const QString &path);

    /**
     * @brief Pick the light- or dark-variant title-bar icon to match the
     * active theme.
     */
    void ApplyThemedWindowIcon();

    /**
     * @brief Slot for `ThemeControl::themeChanged()`. Re-applies the
     * table QSS and repaints the viewport so cells re-query
     * `data()` for the new per-level brushes / fonts.
     */
    void OnThemeChanged();

    /**
     * @brief Locks the header of a session while it runs, and the configuration actions if it is the active one.
     *
     * The state follows from the session, so this can be called at any time.
     */
    void SyncConfigurationUi(const LogSession *session);

    /**
     * @brief Posts a status message for the session currently aliased as active.
     * @param message The message text.
     * @param timeoutMs The display timeout in milliseconds.
     *
     * Background-tab completions queue the message on that session and show it
     * when the tab becomes selected.
     */
    void PostStatusMessage(const QString &message, int timeoutMs);
    void PostStatusMessage(LogSession *origin, const QString &message, int timeoutMs);

    /**
     * @brief Opens (or raises) the modeless shortcuts dialog, building it lazily.
     */
    void ShowShortcutsDialog();

    /**
     * @brief Persists window geometry and dock layout for the next start.
     */
    void SaveWindowChrome() const;

    /**
     * @brief Restores geometry then dock state, or the default arrangement.
     *
     * Hides a visible window for the duration so `QMainWindow::restoreState`
     * does not rebuild dock items while the layout is active. Geometry is
     * applied before dock state.
     *
     * @param geometry Blob from `saveGeometry()`, or empty.
     * @param dockState Blob from `saveState()`, or empty.
     */
    void ApplyWindowChrome(const QByteArray &geometry, const QByteArray &dockState);

    /**
     * @brief Rebuilds the window title from the current session state.
     */
    void UpdateWindowTitle();

    /** @brief Creates the main toolbar and paints the icons. Every action and dock has to exist already. */
    void BuildMainToolbar();

    /** @brief Paints the icons of the window and of all tables again. */
    void RefreshIcons();

    /** @brief Makes the toolbar, the status bar, the title and the menus match the state of the active session. */
    void ShowStateOfActiveSession();

    Ui::MainWindow *ui;
    QVBoxLayout *mLayout;

    /**
     * @brief One guarded record per tab. Order matches `mTabWidget`; tab
     * closure schedules both the session and view for deletion.
     */
    struct WindowTab
    {
        SessionInstanceId id;
        QPointer<LogSession> session;
        QPointer<LogSessionView> view;
        /**
         * @brief Last-focused child, or null until the tab has held focus.
         */
        QPointer<QWidget> lastFocus;
        /**
         * @brief Subscriptions that remain live while this tab is backgrounded.
         *
         * Cleared before the tab leaves `mTabs` so queued completions cannot
         * mutate an unhosted session or a surviving sibling.
         */
        ScopedConnections persistentConnections;
    };

    /**
     * @brief Central tab widget. Qt owns each view page; sessions are
     * children of the window. Null before tab setup completes.
     */
    QTabWidget *mTabWidget = nullptr;

    /**
     * @brief Inline editor overlaid on a tab while it is being renamed.
     */
    QPointer<QLineEdit> mTabRenameEditor;
    /**
     * @brief Tab index owned by `mTabRenameEditor`, or `-1` when idle.
     */
    int mTabRenameIndex = -1;
    /**
     * @brief Text the rename editor started with. Leaving it unchanged keeps automatic naming.
     */
    QString mTabRenameSeed;

    /**
     * @brief One record per tab in `mTabWidget`, in tab-index order.
     * Kept in sync with `mTabWidget->currentIndex()` via
     * `OnActiveTabChanged`. Reordering rewrites the vector via
     * `QTabBar::tabMoved` so a `SessionInstanceId`->index lookup
     * stays correct.
     */
    std::vector<std::unique_ptr<WindowTab>> mTabs;

    /**
     * @brief Stable identity persisted for workspace restore and window routing.
     * Lazily allocated by `WorkspaceWindowUuid()`.
     * `mutable` because `CaptureWorkspaceWindow()` is const
     * but the read seeds the identity on demand.
     */
    mutable QString mWorkspaceWindowUuid;

    /**
     * @brief Guard for `OnActiveTabChanged` re-entrancy during tab
     * construction / destruction (Qt fires `currentChanged` when
     * we add or remove pages before the vectors are consistent).
     */
    bool mSuppressActiveTabChange = false;

    /** @brief Shows how far files are opened and exported. Owned by this window. */
    ProgressPresenter *mProgress = nullptr;
    ThemedIcons *mIcons = nullptr;
    MainToolbar *mMainToolbar = nullptr;
    StreamControls *mStreamControls = nullptr;
    FindController *mFindController = nullptr;
    FilterController *mFilterController = nullptr;
    ColumnMenus *mColumnMenus = nullptr;
    WindowDocks *mDocks = nullptr;
    RowActions *mRowActions = nullptr;
    ExportActions *mExportActions = nullptr;
    HighlightRulesDialog *mHighlightRules = nullptr;
    StatusPanel *mStatusPanel = nullptr;

    /**
     * @brief Non-owning active-tab alias. Each session is parented to this
     * window and tracked by its corresponding tab record.
     */
    LogSession *mSession = nullptr;

    /**
     * @brief Guarded active-tab view alias. The tab widget owns each view
     * and `QPointer` clears during deferred deletion.
     */
    QPointer<LogSessionView> mSessionView;

    /**
     * @brief Connections whose endpoint or callback depends on active-session
     * aliases. Cleared and rebuilt atomically on each tab switch.
     */
    ScopedConnections mSessionConnections;

    /**
     * @brief The models of the active session, so that the code of the window can stay short.
     *
     * They are valid until the destructor of the window ends. Qt then deletes the children in the order in which they
     * were created: first the central widget with all views, then the sessions with their models, then the docks and
     * the dialogs. So the destructor of a dock or a dialog must not use a model.
     */
    RowOrderProxyModel *mRowOrderProxyModel = nullptr;
    LogFilterModel *mSortFilterProxyModel = nullptr;
    /**
     * @brief Non-owning alias into `mSessionView->TableView()`. The table
     * widget is a child of `mSessionView`, not
     * the shell; teardown flows `~MainWindow` → central widget
     * destroy → `~LogSessionView` → child sweep reaches the
     * table. Non-null after ctor.
     */
    LogTableView *mTableView = nullptr;
    LogModel *mModel = nullptr;
    /**
     * @brief Tab management actions. Declared programmatically
     * so the .ui file does not have to carry them: they belong on
     * the File menu (New Tab, Close Tab) and window (Next / Prev
     * Tab, with `Ctrl+Tab` shortcuts that Qt would swallow if
     * bound to a .ui action).
     */
    QAction *mActionNewTab = nullptr;
    QAction *mActionCloseTab = nullptr;
    QAction *mActionRenameTab = nullptr;
    QAction *mActionNextTab = nullptr;
    QAction *mActionPreviousTab = nullptr;
    QAction *mActionOpenInNewTab = nullptr;

    /**
     * @brief Checkable rotation-history Settings action.
     */
    QAction *mActionAutoDetectRotationHistory = nullptr;

    /**
     * @brief Enabled while the current session can undo its expansion.
     */
    QAction *mActionUndoRotationExpansion = nullptr;
    PreferencesEditor *mPreferencesEditor;

    /**
     * @brief Modeless editor for the merged regex-template catalog
     * (`Settings -> Regex templates...`). Created lazily on first
     * menu activation and reused across show/hide so in-flight
     * edits survive a close-reopen. Parented to `this` (Qt-owned).
     * Stays null when there is no template registry (the menu
     * action is disabled in that case).
     */
    RegexTemplatesEditor *mRegexTemplatesEditor = nullptr;

    /** @brief What this window shares with the others. */
    WindowServices mServices;

    /// The zone this window and its sessions show times in. It is passed to the models, parser options and editors.
    loglib::TimeZoneContext mTimeZone = logapp::LoadSystemTimeZone();

    /**
     * @brief Non-owning alias into `mSession->Anchors()`. The `AnchorManager` itself is owned
     * by `mSession` and reaped in reverse order via
     * `~LogSession()` so `~LogModel` runs while its non-owning
     * back-pointer is still valid. Non-null after construction.
     * See the model-quintet aliases block above for the full
     * lifetime discussion and the caveat for consumer QObjects
     * registered after `mSession`.
     */
    AnchorManager *mAnchors = nullptr;

    /**
     * @brief Non-owning alias into `mSession->Highlights()`. Runtime companion to
     * `LogConfiguration::highlightRules`. Constructed before
     * `mModel` inside `LogSession`'s ctor initializer list so
     * the model can hold a non-owning pointer for the paint
     * cascade. Same lifetime story as `mAnchors`.
     */
    HighlightRuleSet *mHighlights = nullptr;

    /**
     * @brief Non-owning alias into `mSessionView->OverviewRailModelPtr()`.
     * The bucket model is a child of `mSessionView`,
     * not the shell. Kept alive even when the rail is hidden so
     * the toggle is instant.
     */
    OverviewRailModel *mOverviewRailModel = nullptr;

    /**
     * @brief Non-owning alias into `mSessionView->OverviewRail()`.
     * Constructed as a child of `mSessionView` so it dies
     * with the tab.
     *
     * Visibility changes preserve the required reparenting:
     * when visible, `LogTableView::AttachOverviewRail` reparents
     * the widget INTO the table view (it lives inside the table's
     * reserved right viewport margin); when hidden,
     * `SetOverviewRailVisible(false)` reparents it back onto
     * `mSessionView`, preventing the widget from being orphaned
     * when its tab closes. The widget is intentionally not placed in
     * `LogSessionView`'s `QVBoxLayout`; the layout stays a
     * single-child stack of the table view. `QPointer` so a
     * teardown-time delete zeroes the slot; the slot is null
     * after `~LogSessionView` runs.
     */
    QPointer<OverviewRailWidget> mOverviewRailWidget;

    /**
     * @brief One snapshot window plus the scoped `destroyed` connection
     * installed by `OpenRecordDetailWindow`. The scoped handle lets
     * `~MainWindow` disconnect only what we wired (a blanket
     * `disconnect` would catch unrelated hooks).
     */

    /**
     * @brief Ctrl+/ action that opens the shortcuts reference dialog.
     */
    QAction *mActionShowShortcuts = nullptr;

    /**
     * @brief Lazy-built shortcuts dialog; kept alive so reopening preserves geometry.
     */
    QPointer<class ShortcutsDialog> mShortcutsDialog;

#ifdef LOGAPP_BUILD_TESTING
    bool mFailNextAutoSaveForTest = false;
#endif
};
