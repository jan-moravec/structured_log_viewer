#include "window/main_window.hpp"
#include "./ui_main_window.h"

#include "dialogs/network_stream_dialog.hpp"
#include "dialogs/regex_templates_editor.hpp"
#include "dialogs/shortcuts_dialog.hpp"
#include "docks/anchors_dock.hpp"
#include "docks/find_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "models/highlight_rule_set.hpp"
#include "session/input_files.hpp"
#include "session/live_stream.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_history_manager.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "settings/regex_template_registry.hpp"
#include "settings/remembered_state.hpp"
#include "support/log_warning.hpp"
#include "support/menu_text.hpp"
#include "support/qstring_path.hpp"
#include "support/time_zones.hpp"
#include "support/user_prompts.hpp"
#include "support/uuid_utils.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "window/action_hints.hpp"
#include "window/column_menus.hpp"
#include "window/export_actions.hpp"
#include "window/filter_controller.hpp"
#include "window/find_controller.hpp"
#include "window/highlight_rules_dialog.hpp"
#include "window/main_toolbar.hpp"
#include "window/progress_presenter.hpp"
#include "window/row_actions.hpp"
#include "window/status_panel.hpp"
#include "window/stream_controls.hpp"
#include "window/themed_icons.hpp"
#include "window/window_docks.hpp"
#include "window/window_title.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/config/session_bundle_format.hpp>
#include <loglib/core/diagnostic_fields.hpp>
#include <loglib/input/stdin_bytes_producer.hpp>
#include <loglib/support/theme.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDockWidget>
#include <QDropEvent>
#include <QEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QPointF>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QStringList>
#include <QTabBar>
#include <QTabWidget>
#include <QToolBar>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{

/**
 * The filter of the dialogs that open logs. It names the compressed variant of every log extension, because the
 * rotated logs that people open are often compressed. Open Log Stream has a filter of its own, as it cannot follow a
 * compressed file.
 */
[[nodiscard]] QString OpenLogsFilter()
{
    return MainWindow::tr(
        "Structured Logs (*.json *.jsonl *.ndjson *.logfmt *.csv *.log *.txt "
        "*.json.gz *.jsonl.gz *.ndjson.gz *.logfmt.gz *.csv.gz *.log.gz *.txt.gz "
        "*.json.bz2 *.jsonl.bz2 *.ndjson.bz2 *.logfmt.bz2 *.csv.bz2 *.log.bz2 *.txt.bz2 "
        "*.json.xz *.jsonl.xz *.ndjson.xz *.logfmt.xz *.csv.xz *.log.xz *.txt.xz "
        "*.json.zst *.jsonl.zst *.ndjson.zst *.logfmt.zst *.csv.zst *.log.zst *.txt.zst "
        "*.gz *.bz2 *.xz *.zst *.slvbundle);;All Files (*.*)"
    );
}

// Use relative recent-session times, with absolute dates after 30 days.
QString FormatRelativeTimestamp(qint64 timestampMsEpoch, qint64 nowMs)
{
    if (timestampMsEpoch <= 0)
    {
        return {};
    }
    // Treat clock skew (timestamp in our future) as "just now".
    const qint64 diffMs = std::max<qint64>(nowMs - timestampMsEpoch, 0);
    constexpr qint64 SECOND_MS = 1000;
    constexpr qint64 MINUTE_MS = 60 * SECOND_MS;
    constexpr qint64 HOUR_MS = 60 * MINUTE_MS;
    constexpr qint64 DAY_MS = 24 * HOUR_MS;
    if (diffMs < MINUTE_MS)
    {
        return QStringLiteral("just now");
    }
    if (diffMs < HOUR_MS)
    {
        const qint64 minutes = diffMs / MINUTE_MS;
        return QStringLiteral("%1 %2 ago").arg(minutes).arg(minutes == 1 ? "minute" : "minutes");
    }
    if (diffMs < DAY_MS)
    {
        const qint64 hours = diffMs / HOUR_MS;
        return QStringLiteral("%1 %2 ago").arg(hours).arg(hours == 1 ? "hour" : "hours");
    }
    const qint64 days = diffMs / DAY_MS;
    constexpr qint64 RELATIVE_DAYS_CUTOFF = 30;
    if (days < RELATIVE_DAYS_CUTOFF)
    {
        return QStringLiteral("%1 %2 ago").arg(days).arg(days == 1 ? "day" : "days");
    }
    return QDateTime::fromMSecsSinceEpoch(timestampMsEpoch).toLocalTime().toString(QStringLiteral("yyyy-MM-dd"));
}

constexpr int STATUS_MESSAGE_TIMEOUT_MS = static_cast<int>(StatusPanel::MESSAGE_TIMEOUT.count());

/** Whether saving the session writes its columns only, because standard input cannot be read again. */
bool SavesColumnsOnly(const LogSession &session)
{
    const auto &source = session.CurrentSource();
    return source.has_value() && source->kind == loglib::SourceDescriptor::Kind::Stdin;
}

/** Whether a tab has nothing that a new source would replace. A file that is still being opened is ignored. */
[[nodiscard]] bool HasNothingLoaded(const LogSession &session)
{
    return !session.CurrentSource().has_value() && session.Model()->rowCount() == 0;
}

} // namespace

MainWindow::MainWindow(WindowServices services, ChromeRestore chromeRestore, QWidget *parent)
    : QMainWindow(parent),
      ui(new Ui::MainWindow),
      mProgress(new ProgressPresenter(this)),
      mServices(std::move(services))
{
    ui->setupUi(this);
    ApplyThemedWindowIcon();
    setAcceptDrops(true);

    // The active session owns the model objects; the shell keeps non-owning aliases.
    mSession = new LogSession(mServices.settings, mServices.theme, mServices.history, this, mServices.loggers);
    PrepareSession(mSession);
    // Seed model aliases before constructing the view that supplies widget aliases.
    SetActiveSessionAliases(mSession, /*view=*/nullptr);

    // Title projection requires a constructed active session.
    UpdateWindowTitle();

    // Scoped subscriptions are installed after every referenced widget exists.

    // Preserve platform content margins while each tab page owns its zero-margin view layout.
    // `addTab` establishes Qt ownership for the initially unparented view.
    mSessionView = new LogSessionView(mSession, mServices.theme);
    mTabWidget = new QTabWidget(ui->centralWidget);
    mTabWidget->setTabsClosable(true);
    mTabWidget->setMovable(true);
    mTabWidget->setDocumentMode(true);
    mTabWidget->setUsesScrollButtons(true);
    mTabWidget->setElideMode(Qt::ElideRight);
    // QTabWidget exposes this container name; QTabBar exposes each tab's visible text.
    mTabWidget->setAccessibleName(tr("Session Tabs"));
    mLayout = new QVBoxLayout(ui->centralWidget);
    mLayout->addWidget(mTabWidget, 1);

    {
        // Adding the first page fires `currentChanged(0)` before
        // `mTabs` has an entry -- guard so `OnActiveTabChanged`
        // does not run against an inconsistent vector.
        const SuppressActiveTabChangeScope suppress(*this);
        mTabWidget->addTab(mSessionView, tr("Untitled"));
    }

    auto initialTab = std::make_unique<WindowTab>();
    initialTab->id = mSession->InstanceId();
    initialTab->session = mSession;
    initialTab->view = mSessionView;
    mTabs.push_back(std::move(initialTab));

    // Complete view aliases after the tab page exists.
    SetActiveSessionAliases(mSession, mSessionView);

    // Wire the tab strip signals. `currentChanged` drives the full
    // rebind sequence (`OnActiveTabChanged`); `tabCloseRequested`
    // routes the built-in close button through `CloseTabAtIndex`
    // so the handling of the last tab stays in one place.
    // `tabMoved` on the underlying `QTabBar` keeps `mTabs` in
    // lockstep with the strip's index order.
    connect(mTabWidget, &QTabWidget::currentChanged, this, &MainWindow::OnActiveTabChanged);
    connect(mTabWidget, &QTabWidget::tabCloseRequested, this, &MainWindow::CloseTabAtIndex);
    connect(mTabWidget->tabBar(), &QTabBar::tabMoved, this, [this](int from, int to) {
        FinishTabRename(false);
        if (from < 0 || to < 0 || std::cmp_greater_equal(from, mTabs.size()) ||
            std::cmp_greater_equal(to, mTabs.size()))
        {
            return;
        }
        auto moved = std::move(mTabs[from]);
        mTabs.erase(mTabs.begin() + from);
        mTabs.insert(mTabs.begin() + to, std::move(moved));
    });
    QTabBar *tabBar = mTabWidget->tabBar();
    tabBar->setFocusPolicy(Qt::ClickFocus);
    tabBar->setContextMenuPolicy(Qt::CustomContextMenu);
    tabBar->installEventFilter(this);
    connect(tabBar, &QTabBar::customContextMenuRequested, this, [this](const QPoint &pos) {
        if (mTabWidget == nullptr)
        {
            return;
        }
        const QTabBar *bar = mTabWidget->tabBar();
        if (bar == nullptr)
        {
            return;
        }
        const int index = bar->tabAt(pos);
        if (index < 0)
        {
            return;
        }
        QMenu menu(this);
        QAction *const rename = menu.addAction(tr("Rename Tab"));
        rename->setShortcut(QKeySequence(Qt::Key_F2));
        const QAction *chosen = menu.exec(bar->mapToGlobal(pos));
        if (chosen == rename)
        {
            StartTabRename(index);
        }
    });

    // Background tabs still need dirty, chrome, and origin-bound completion updates.
    InstallPerTabPersistentConnections(mSession);
    UpdateTabStripVisibility();

    // LogSessionView owns intrinsic table setup; the shell adds only shared UI wiring.

    // Single entry point for both Preferences-driven and
    // OS-driven theme refreshes. Skipped in the no-theme test
    // fixture path; theme-dependent assertions wire the themed
    // overload of `MainWindow`.
    if (mServices.theme != nullptr)
    {
        connect(mServices.theme, &ThemeControl::themeChanged, this, &MainWindow::OnThemeChanged);
    }

    // Rebuild on demand. This is the only escape hatch when every
    // header section is hidden (right-click needs a visible section).
    connect(ui->menuView, &QMenu::aboutToShow, this, &MainWindow::RebuildViewMenu);

    connect(ui->actionNewSession, &QAction::triggered, this, &MainWindow::NewSession);
    connect(ui->actionNewWindow, &QAction::triggered, this, &MainWindow::NewWindow);
    // Disabled without a manager; `NewWindow` would no-op anyway,
    // but the menu state makes the affordance visible.
    ui->actionNewWindow->setEnabled(mServices.history != nullptr);
    connect(ui->actionOpen, &QAction::triggered, this, &MainWindow::OpenFiles);

    // Programmatic actions keep tab commands together without changing the UI form.
    //
    // Shortcuts:
    //   New Tab       Ctrl+T           (also QKeySequence::AddTab)
    //   Close Tab     Ctrl+W           (also QKeySequence::Close)
    //   Next Tab      Ctrl+Tab         (also QKeySequence::NextChild)
    //   Previous Tab  Ctrl+Shift+Tab   (also QKeySequence::PreviousChild)
    //   Open in Tab   (menu-only; Ctrl+Shift+T is already Follow tail)
    //
    // Window scope prevents identical shortcuts in peer windows from becoming ambiguous.
    // `addAction` registers the action on the window so
    // `QAction::shortcut()` works whether or not the action lands
    // in a menu bar.
    mActionNewTab = new QAction(tr("New &Tab"), this);
    mActionNewTab->setShortcut(QKeySequence(QStringLiteral("Ctrl+T")));
    mActionNewTab->setShortcutContext(Qt::WindowShortcut);
    mActionNewTab->setToolTip(tr("Open a new empty tab in this window."));
    connect(mActionNewTab, &QAction::triggered, this, [this]() { AddNewTab(/*makeActive=*/true); });
    addAction(mActionNewTab);

    mActionCloseTab = new QAction(tr("&Close Tab"), this);
    mActionCloseTab->setShortcut(QKeySequence(QStringLiteral("Ctrl+W")));
    mActionCloseTab->setShortcutContext(Qt::WindowShortcut);
    mActionCloseTab->setToolTip(tr("Close the current tab. Closing the last tab keeps the window open."));
    connect(mActionCloseTab, &QAction::triggered, this, [this]() {
        if (mTabWidget != nullptr)
        {
            CloseTabAtIndex(mTabWidget->currentIndex());
        }
    });
    addAction(mActionCloseTab);

    mActionRenameTab = new QAction(tr("&Rename Tab"), this);
    mActionRenameTab->setObjectName(QStringLiteral("actionRenameTab"));
    // F2 is the window-scope jump-to-next-anchor shortcut. Rename
    // uses F2 only while the tab strip has focus; see `eventFilter`.
    mActionRenameTab->setToolTip(tr("Rename the current tab. Press F2 while the tab strip is focused."));
    connect(mActionRenameTab, &QAction::triggered, this, [this]() {
        if (mTabWidget != nullptr)
        {
            StartTabRename(mTabWidget->currentIndex());
        }
    });
    addAction(mActionRenameTab);

    mActionNextTab = new QAction(tr("Next Tab"), this);
    // Mirror common browser-style tab navigation shortcuts.
    // Qt tolerates duplicate sequences on a single `QAction` (both
    // fire the same slot); the primary `Ctrl+Tab` binding stays
    // first so the shortcut sheet and menu render it, and the
    // page-navigation alias is offered as a secondary. No
    // platform-native collision on Windows / Linux / macOS -- the
    // sequences are unused by the surrounding widget hierarchy
    // once a `MainWindow` is focused.
    mActionNextTab->setShortcuts(
        {QKeySequence(QStringLiteral("Ctrl+Tab")), QKeySequence(QStringLiteral("Ctrl+PgDown"))}
    );
    mActionNextTab->setShortcutContext(Qt::WindowShortcut);
    connect(mActionNextTab, &QAction::triggered, this, [this]() {
        if (mTabWidget == nullptr || mTabWidget->count() < 2)
        {
            return;
        }
        const int next = (mTabWidget->currentIndex() + 1) % mTabWidget->count();
        mTabWidget->setCurrentIndex(next);
    });
    addAction(mActionNextTab);

    mActionPreviousTab = new QAction(tr("Previous Tab"), this);
    // Mirror common browser-style tab navigation shortcuts.
    mActionPreviousTab->setShortcuts(
        {QKeySequence(QStringLiteral("Ctrl+Shift+Tab")), QKeySequence(QStringLiteral("Ctrl+PgUp"))}
    );
    mActionPreviousTab->setShortcutContext(Qt::WindowShortcut);
    connect(mActionPreviousTab, &QAction::triggered, this, [this]() {
        if (mTabWidget == nullptr || mTabWidget->count() < 2)
        {
            return;
        }
        const int prev = (mTabWidget->currentIndex() + mTabWidget->count() - 1) % mTabWidget->count();
        mTabWidget->setCurrentIndex(prev);
    });
    addAction(mActionPreviousTab);

    mActionOpenInNewTab = new QAction(tr("Open in New Ta&b..."), this);
    mActionOpenInNewTab->setObjectName(QStringLiteral("actionOpenInNewTab"));
    // No shortcut because Ctrl+Shift+T already controls Follow tail.
    mActionOpenInNewTab->setToolTip(tr("Open one or more log files in a new tab, without touching the current tab."));
    connect(mActionOpenInNewTab, &QAction::triggered, this, [this]() {
        // Prompt first so cancellation does not leave an empty tab.
        const bool forceReplace = QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier);
        const QStringList files = mServices.prompts.ChooseFilesToOpen(
            this, {.title = tr("Select Log Files"), .folder = remembered::OpenFolder(), .filter = OpenLogsFilter()}
        );
        if (files.isEmpty())
        {
            return;
        }
        remembered::RememberOpenFolderOf(files.first());
        AddNewTab(/*makeActive=*/true);
        DispatchMixedOpenInput(files, forceReplace ? OpenMode::Replace : OpenMode::Append);
    });
    addAction(mActionOpenInNewTab);

    // Insert the tab actions on the File menu after `New Session`
    // so the menu order stays New Window / New Session / New Tab /
    // Open. Fallback to `insertAction` on the menu's first action
    // if `actionNewSession` was not found.
    if (ui->menuFile != nullptr && ui->actionOpen != nullptr)
    {
        ui->menuFile->insertAction(ui->actionOpen, mActionNewTab);
        ui->menuFile->insertAction(ui->actionOpen, mActionOpenInNewTab);
        ui->menuFile->insertSeparator(ui->actionOpen);
        // Close Tab lives before Exit so the destructive actions
        // stay grouped near the bottom of the File menu.
        if (ui->actionExit != nullptr)
        {
            ui->menuFile->insertAction(ui->actionExit, mActionRenameTab);
            ui->menuFile->insertAction(ui->actionExit, mActionCloseTab);
            ui->menuFile->insertSeparator(ui->actionExit);
        }
    }

    // Rebuild the Recent Sessions submenu on `aboutToShow` so
    // sibling-window mutations show up without us reacting to every
    // `changed()` signal.
    if (ui->menuRecentSessions != nullptr)
    {
        // QMenu hides per-action tooltips unless this is set.
        ui->menuRecentSessions->setToolTipsVisible(true);
        connect(ui->menuRecentSessions, &QMenu::aboutToShow, this, &MainWindow::RebuildRecentSessionsMenu);
    }
    connect(ui->actionOpenLogStream, &QAction::triggered, this, &MainWindow::OpenLogStream);
    connect(ui->actionOpenNetworkStream, &QAction::triggered, this, &MainWindow::OpenNetworkStream);
    connect(ui->actionSaveConfiguration, &QAction::triggered, this, &MainWindow::SaveConfiguration);
    connect(ui->actionSaveSession, &QAction::triggered, this, &MainWindow::SaveSession);
    connect(ui->actionLoadConfiguration, &QAction::triggered, this, &MainWindow::LoadConfiguration);
    mExportActions = new ExportActions(mServices.prompts, this);
    connect(ui->actionExportFilteredRows, &QAction::triggered, mExportActions, &ExportActions::ExportRows);
    connect(ui->actionExportSessionBundle, &QAction::triggered, mExportActions, &ExportActions::ExportBundle);
    // File -> Exit quits the whole application. `closeAllWindows`
    // fires `closeEvent` on every top-level so each window's
    // auto-save flush runs; the default `quitOnLastWindowClosed`
    // then triggers the `aboutToQuit` fan. We deliberately don't
    // also call `QApplication::quit()` so a window that vetoes its
    // close (`event->ignore()`) keeps the app alive.
    connect(ui->actionExit, &QAction::triggered, this, [] { QApplication::closeAllWindows(); });

    // Goto Line / Goto Timestamp actions (Edit menu; `Ctrl+G`
    // and `Ctrl+Shift+G`).
    connect(ui->actionGotoLine, &QAction::triggered, this, [this] { mSessionView->PromptGotoLine(); });
    connect(ui->actionGotoTimestamp, &QAction::triggered, this, [this] { mSessionView->PromptGotoTimestamp(); });

    mFilterController = new FilterController(ui->menuFilters, ui->actionClearAllFilters, mServices.theme, this);
    connect(ui->actionAddFilter, &QAction::triggered, mFilterController, [this] { mFilterController->AddFilter(); });
    connect(ui->actionAdvancedFilter, &QAction::triggered, mFilterController, &FilterController::OpenAdvancedEditor);
    connect(mFilterController, &FilterController::statusMessage, this, [this](const QString &message) {
        statusBar()->showMessage(message, STATUS_MESSAGE_TIMEOUT_MS);
    });

    mColumnMenus = new ColumnMenus(ui->menuSort, ui->actionClearSort, mFilterController, mServices.theme, this);

    mIcons = new ThemedIcons(this);
    mStreamControls = new StreamControls(
        {.pause = ui->actionPauseStream, .follow = ui->actionFollowTail, .stop = ui->actionStopStream}, *mIcons, this
    );
    connect(mStreamControls, &StreamControls::ticked, this, &MainWindow::UpdateWindowTitle);

    mDocks =
        new WindowDocks(ui->actionToggleRecordDetails, mFilterController, mServices.settings, mServices.theme, this);
    mFindController = new FindController(mDocks->Find(), this);
    ui->actionFind->setToolTip(tr("Find in logs. Press again to close."));
    connect(ui->actionFind, &QAction::triggered, mFindController, &FindController::Toggle);
    mRowActions = new RowActions(mFilterController, mDocks->Anchors(), mServices.theme, this);
    mHighlightRules = new HighlightRulesDialog(mServices.theme, this);
    connect(ui->actionHighlightRules, &QAction::triggered, mHighlightRules, &HighlightRulesDialog::Open);

    mStatusPanel = new StatusPanel(statusBar());
    connect(mStatusPanel, &StatusPanel::clearFiltersClicked, ui->actionClearAllFilters, &QAction::trigger);
    connect(mStatusPanel, &StatusPanel::clearSortClicked, ui->actionClearSort, &QAction::trigger);
    connect(mStatusPanel, &StatusPanel::mismatchedColumnsClicked, mColumnMenus, &ColumnMenus::ShowDiagnostics);
    connect(mColumnMenus, &ColumnMenus::columnEdited, mStatusPanel, &StatusPanel::RefreshMismatchedColumns);
    connect(mStatusPanel, &StatusPanel::parseErrorsClicked, mDocks, &WindowDocks::RevealParseErrors);
    connect(mDocks->ParseErrors(), &ParseErrorsDock::countChanged, mStatusPanel, &StatusPanel::ShowParseErrorCount);
    connect(mStreamControls, &StreamControls::ticked, mStatusPanel, &StatusPanel::RefreshSource);

    mPreferencesEditor = new PreferencesEditor(mServices.settings, mServices.theme, this);
    connect(ui->actionPreferences, &QAction::triggered, this, [this]() {
        mPreferencesEditor->UpdateFields();
        mPreferencesEditor->show();
        mPreferencesEditor->raise();
        mPreferencesEditor->activateWindow();
    });

    if (ui->menuSettings != nullptr)
    {
        mActionAutoDetectRotationHistory = new QAction(tr("&Auto-detect rotated log history"), this);
        mActionAutoDetectRotationHistory->setObjectName(QStringLiteral("actionAutoDetectRotationHistory"));
        mActionAutoDetectRotationHistory->setCheckable(true);
        mActionAutoDetectRotationHistory->setToolTip(
            tr("When opening a log file, also load its rotated companions (`app.log.1`, "
               "`app.log-2025-04-28.gz`, ...) as the older prefix of the merged view.")
        );
        connect(mActionAutoDetectRotationHistory, &QAction::toggled, this, &MainWindow::OnRotationHistoryPrefToggled);
        ui->menuSettings->addSeparator();
        ui->menuSettings->addAction(mActionAutoDetectRotationHistory);

        mActionUndoRotationExpansion = new QAction(tr("&Undo rotated history expansion"), this);
        mActionUndoRotationExpansion->setObjectName(QStringLiteral("actionUndoRotationExpansion"));
        mActionUndoRotationExpansion->setEnabled(false);
        mActionUndoRotationExpansion->setToolTip(
            tr("Revert to opening just the primary file; drops the auto-loaded rotated companions.")
        );
        connect(mActionUndoRotationExpansion, &QAction::triggered, this, &MainWindow::UndoRotationExpansion);
        ui->menuSettings->addAction(mActionUndoRotationExpansion);

        SyncRotationHistoryActions();
    }

    // Settings -> Regex templates... opens the dedicated editor.
    // Built lazily so the widget tree only materialises on first
    // visit. Disabled without a registry (test fixtures / ad-hoc
    // instances) since the editor exists to mutate one.
    if (mServices.templates != nullptr)
    {
        connect(ui->actionRegexTemplates, &QAction::triggered, this, [this]() {
            if (mRegexTemplatesEditor == nullptr)
            {
                mRegexTemplatesEditor = new RegexTemplatesEditor(mServices.templates, this);
            }
            else
            {
                // Refresh on every menu open so out-of-band
                // registry changes (e.g. a Reload elsewhere) are
                // reflected in the list.
                mRegexTemplatesEditor->RefreshList();
            }
            mRegexTemplatesEditor->show();
            mRegexTemplatesEditor->raise();
            mRegexTemplatesEditor->activateWindow();
        });
    }
    else
    {
        ui->actionRegexTemplates->setEnabled(false);
        ui->actionRegexTemplates->setToolTip(
            tr("Regex templates editor needs a RegexTemplateRegistry (production-only).")
        );
    }

    // Ctrl+/ opens the shortcuts reference. Registered programmatically so it
    // works without taking a slot in any menu.
    mActionShowShortcuts = new QAction(tr("Keyboard Shortcuts"), this);
    mActionShowShortcuts->setObjectName(QStringLiteral("actionShowShortcuts"));
    mActionShowShortcuts->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Slash));
    mActionShowShortcuts->setToolTip(tr("Show every keyboard shortcut available in this window."));
    addAction(mActionShowShortcuts);
    connect(mActionShowShortcuts, &QAction::triggered, this, &MainWindow::ShowShortcutsDialog);

    // Run after every action is wired so they can all be decorated in one pass.
    logapp::AddActionHints(*this);

    // Persistent primary toolbar. Built after every referenced
    // action exists -- both .ui actions (`ui->action*`) and the
    // programmatic dock toggles (`mActionToggleFind`,
    // `mActionToggleAnchors`) and `mStreamToolbar` (the new bar
    // is inserted ahead of it) -- and before persisted chrome
    // so `restoreState` can place the toolbar in its saved dock area.
    BuildMainToolbar();

    // Run after every dock/toolbar has its `objectName` so `restoreState`
    // can resolve them. `Deferred` skips this so workspace restore can
    // apply chrome once, while the window is still hidden. No-op on
    // first launch except for the default tabified dock pairs.
    if (chromeRestore == ChromeRestore::FromSettings)
    {
        RestoreWindowChrome();
    }

    // Install scoped subscriptions only after all receivers exist.
    InstallActiveSessionConnections();

    mProgress->SetActiveSession(mSession);

    // The start card and the shortcut list read the menus, and the View menu is empty until its first build.
    RebuildViewMenu();

    // Timezone database initialisation lives in
    // `MainWindow::InitializeTimezoneDatabase`, called synchronously
    // from `main()` (and the QtTest fixture) before any window is
    // constructed. The constructor therefore stays free of
    // process-global side effects.
}

// `hostedSessions()` / `std::vector::reserve` can theoretically throw
// `bad_array_new_length`; clang-tidy models that as an escaping exception.
// NOLINTNEXTLINE(bugprone-exception-escape)
MainWindow::~MainWindow()
{
    // An open preferences dialog brings the old look back when it is deleted. This window follows the theme and the
    // preferences, so that has to happen while the window is complete.
    delete mPreferencesEditor;
    mPreferencesEditor = nullptr;

    // From here on nothing that happens in a session or in a dock may reach this window or its parts.
    mFindController->Bind(nullptr, nullptr);
    mColumnMenus->Bind(nullptr, nullptr);
    mFilterController->Bind(nullptr);
    mDocks->Bind(nullptr, nullptr);
    mRowActions->Bind(nullptr, nullptr);
    mExportActions->Bind(nullptr, nullptr);
    mHighlightRules->Bind(nullptr);
    mSessionConnections.Clear();
    // Per-tab callbacks must not outlive shell members they access.
    for (auto &tab : mTabs)
    {
        if (tab != nullptr)
        {
            tab->persistentConnections.Clear();
        }
    }

    // Stop the workers now, because their sessions are deleted after the members of this window are gone.
    for (LogSession *session : hostedSessions())
    {
        session->Loader()->ResetForNewSource();
    }

    // The destructor of QWidget hides the docks and then deletes them. Their signals, such as visibilityChanged, would
    // run callbacks that use members and actions of a window that is already gone.
    const auto docks = findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly);
    for (const QDockWidget *dock : docks)
    {
        disconnect(dock, nullptr, this, nullptr);
    }
    delete ui;
}

// Active-session aliases and scoped subscriptions switch as one unit.

std::vector<LogSession *> MainWindow::hostedSessions() const
{
    // Callers such as the modified mark of the window and new preferences concern every tab, not just the active one.
    // Fall back to the active session while the window is being built, when there are no tabs yet.
    std::vector<LogSession *> sessions;
    if (!mTabs.empty())
    {
        sessions.reserve(mTabs.size());
        for (const auto &tab : mTabs)
        {
            if (tab != nullptr && tab->session != nullptr)
            {
                sessions.push_back(tab->session.data());
            }
        }
        return sessions;
    }
    if (mSession != nullptr)
    {
        sessions.push_back(mSession);
    }
    return sessions;
}

void MainWindow::SetActiveSessionAliases(LogSession *session, LogSessionView *view) noexcept
{
    Q_ASSERT_X(session != nullptr, "MainWindow::SetActiveSessionAliases", "session must not be null");
    if (session == nullptr)
    {
        return;
    }

    // Session-quintet aliases. Refresh unconditionally so callers
    // Refresh all model aliases together on every tab switch.
    mSession = session;
    mAnchors = session->Anchors();
    mHighlights = session->Highlights();
    mModel = session->Model();
    mRowOrderProxyModel = session->RowOrderProxy();
    mSortFilterProxyModel = session->FilterProxy();

    // View aliases. The ctor calls this once with view=nullptr
    // before `mSessionView` exists (so `mSession`-only reads work
    // between the two constructions), and once with view non-null
    // after `mSessionView` is constructed. Guard the view-side
    // aliases so the first call does not overwrite the view slots
    // with garbage.
    if (view != nullptr)
    {
        mSessionView = view;
        mTableView = view->TableView();
        mOverviewRailModel = view->OverviewRailModelPtr();
        mOverviewRailWidget = view->OverviewRail();
    }
}

// Tab lifecycle.

int MainWindow::TabCount() const noexcept
{
    return mTabWidget != nullptr ? mTabWidget->count() : 0;
}

int MainWindow::ActiveTabIndex() const noexcept
{
    return mTabWidget != nullptr ? mTabWidget->currentIndex() : -1;
}

int MainWindow::TabIndexForSession(SessionInstanceId id) const noexcept
{
    if (!id.isValid())
    {
        return -1;
    }
    for (int index = 0; std::cmp_less(index, mTabs.size()); ++index)
    {
        if (mTabs[index] != nullptr && mTabs[index]->id == id)
        {
            return index;
        }
    }
    return -1;
}

LogSession *MainWindow::HostedSession(SessionInstanceId id) const noexcept
{
    return SessionAtTab(TabIndexForSession(id));
}

LogSession *MainWindow::SessionAtTab(int index) const noexcept
{
    if (index < 0 || std::cmp_greater_equal(index, mTabs.size()) || mTabs[index] == nullptr)
    {
        return nullptr;
    }
    return mTabs[index]->session.data();
}

LogSessionView *MainWindow::ViewAtTab(int index) const noexcept
{
    if (index < 0 || std::cmp_greater_equal(index, mTabs.size()) || mTabs[index] == nullptr)
    {
        return nullptr;
    }
    return mTabs[index]->view.data();
}

void MainWindow::PrepareSession(LogSession *session)
{
    session->Model()->SetTimeZone(mTimeZone);
    session->Loader()->SetTemplates(mServices.templates);
}

SessionInstanceId MainWindow::AddNewTab(bool makeActive, SessionInstanceId id)
{
    if (mTabWidget == nullptr)
    {
        return {};
    }

    // Fresh session parented on `this` (MainWindow) so its lifetime
    // tracks the window's, not any specific tab's view widget. Same
    // shape as the ctor's initial `mSession` construction. The view
    // is parented to nullptr because `QTabWidget::addTab` reparents
    // it onto the strip's internal stacked widget in one step.
    auto *session = new LogSession(mServices.settings, mServices.theme, mServices.history, this, mServices.loggers, id);
    PrepareSession(session);
    auto *view = new LogSessionView(session, mServices.theme);

    auto record = std::make_unique<WindowTab>();
    record->id = session->InstanceId();
    record->session = session;
    record->view = view;
    mTabs.push_back(std::move(record));

    int newIndex = -1;
    {
        // The `addTab` call fires `currentChanged` iff this becomes
        // the new current index (typically only for the first tab
        // in an empty strip). Guard it so `OnActiveTabChanged` does
        // not attempt a mid-construction rebind: we handle the
        // activation explicitly via `setCurrentIndex` below when
        // `makeActive` is true.
        const SuppressActiveTabChangeScope suppress(*this);
        newIndex = mTabWidget->addTab(view, tr("Untitled"));
    }

    InstallPerTabPersistentConnections(session);
    RefreshTabChrome(session);

    if (makeActive && newIndex >= 0)
    {
        mTabWidget->setCurrentIndex(newIndex);
    }
    return session->InstanceId();
}

void MainWindow::InstallPerTabPersistentConnections(LogSession *session)
{
    if (session == nullptr)
    {
        return;
    }
    WindowTab *tab = nullptr;
    for (auto &record : mTabs)
    {
        if (record != nullptr && record->session.data() == session)
        {
            tab = record.get();
            break;
        }
    }
    if (tab == nullptr)
    {
        return;
    }

    // The connections end before the tab is deleted, so they can hold on to its session and view.
    LogSessionView *const view = tab->view.data();
    ScopedConnections &connections = tab->persistentConnections;
    connections += connect(session, &LogSession::presentationChanged, this, [this, session] {
        RefreshTabChrome(session);
        SyncConfigurationUi(session);
        if (session == mSession)
        {
            ShowStateOfActiveSession();
        }
    });
    connections +=
        connect(session, &LogSession::filtersDirtyChanged, this, [this](bool /*dirty*/) { UpdateWindowTitle(); });
    connections += connect(session, &LogSession::firstLiveRowsArrived, this, &MainWindow::UpdateWindowTitle);
    connections += connect(session, &LogSession::configurationApplied, this, &MainWindow::UpdateWindowTitle);
    connections += connect(
        session,
        &LogSession::errorsReported,
        this,
        [this, session](const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source) {
            mDocks->ShowParseErrors(session, title, errors, source);
        }
    );
    connections += connect(session, &LogSession::statusMessage, this, [this, session](const QString &message) {
        PostStatusMessage(session, message, STATUS_MESSAGE_TIMEOUT_MS);
    });
    connections +=
        connect(session, &LogSession::failed, this, [this, session](const QString &title, const QString &message) {
            ShowFailure(session, title, message);
        });
    const SessionLoader *const loader = session->Loader();
    connections +=
        connect(loader, &SessionLoader::sourceReset, this, [this, session] { mDocks->ForgetParseErrors(session); });
    connections += connect(loader, &SessionLoader::loadingFinished, this, [this, session] {
        if (session == mSession)
        {
            ShowStateOfActiveSession();
        }
    });
    mProgress->AddSession(session, view);
}

void MainWindow::ApplyPendingPresentation(LogSession *session)
{
    if (session == nullptr)
    {
        return;
    }
    const SessionPendingPresentation pending = session->TakePendingPresentation();
    RefreshTabChrome(session);
    if (!pending.statusMessage.isEmpty())
    {
        statusBar()->showMessage(pending.statusMessage, pending.statusTimeoutMs);
    }
    if (pending.raiseParseErrors)
    {
        mDocks->RevealParseErrors();
    }
    if (pending.failureMessage.isEmpty())
    {
        return;
    }
    mServices.prompts.Show(this, UserPrompts::Severity::Warning, pending.failureTitle, pending.failureMessage);
}

SessionInstanceId MainWindow::AddNewTabForTest(bool makeActive)
{
    return AddNewTab(makeActive);
}

void MainWindow::RenameTabForTest(int index, const QString &label)
{
    ApplyCustomTabLabel(index, label);
}

void MainWindow::StartTabRenameForTest(int index)
{
    StartTabRename(index);
}

void MainWindow::ActivateTabForTest(int index)
{
    if (mTabWidget != nullptr && index >= 0 && index < mTabWidget->count())
    {
        mTabWidget->setCurrentIndex(index);
    }
}

void MainWindow::CloseTabForTest(int index)
{
    CloseTabAtIndex(index);
}

void MainWindow::CloseTabAtIndex(int index)
{
    if (mTabWidget == nullptr || index < 0 || std::cmp_greater_equal(index, mTabs.size()))
    {
        return;
    }

    if (mTabRenameIndex == index)
    {
        FinishTabRename(false);
    }

    // The window always keeps one tab, so the final one is reset. NewSession asks about unsaved changes.
    if (mTabWidget->count() <= 1)
    {
        NewSession();
        return;
    }

    // Preserve the active tab. Close-decision autosave uses origin
    // aliases and does not require activating a background tab.
    LogSession *closingSessionMutable = SessionAtTab(index);
    if (!PrepareSessionClose(closingSessionMutable))
    {
        return;
    }
    // Preserve index validity while ownership moves out of the tab record:
    //   (1) disconnect that tab's persistent connections,
    //   (2) drop it from the hosted registry,
    //   (3) `removeTab` (fires `currentChanged(newIndex)` if the
    //       removed tab was current; `OnActiveTabChanged` rebinds
    //       the surviving session and view together),
    //   (4) stop the workers of the unhosted session and drop its
    //       rows,
    //   (5) `deleteLater` both owned QObjects so any remaining
    //       callbacks unwind on the event loop rather than mid-
    //       destructor.
    LogSession *session = mTabs[index] ? mTabs[index]->session.data() : nullptr;
    LogSessionView *view = mTabs[index] ? mTabs[index]->view.data() : nullptr;
    if (mTabs[index] != nullptr)
    {
        mTabs[index]->persistentConnections.Clear();
    }
    mProgress->RemoveSession(session);

    mTabs.erase(mTabs.begin() + index);
    mTabWidget->removeTab(index);
    UpdateTabStripVisibility();

    if (session != nullptr)
    {
        session->Loader()->ResetForNewSource();
    }

    if (view != nullptr)
    {
        view->setParent(nullptr);
        view->deleteLater();
    }
    if (session != nullptr)
    {
        session->deleteLater();
    }
    // The closed tab may have been the only one with unsaved changes.
    AggregateWindowModified();
}

void MainWindow::OnActiveTabChanged(int newIndex)
{
    if (mSuppressActiveTabChange)
    {
        return;
    }
    if (mTabWidget == nullptr || newIndex < 0 || std::cmp_greater_equal(newIndex, mTabs.size()))
    {
        return;
    }
    auto &record = mTabs[newIndex];
    if (record == nullptr)
    {
        return;
    }
    LogSession *newSession = record->session.data();
    LogSessionView *newView = record->view.data();
    if (newSession == nullptr || newView == nullptr)
    {
        return;
    }

    // Reordering can report the current session again; avoid a redundant rebind.
    if (newSession == mSession)
    {
        return;
    }

    // (1) Save outgoing tab's focus widget so a later re-activate
    // restores what the user was on. Best-effort: focus may live
    // in a dock or dialog (application focus), which we do not
    // attempt to restore per-tab.
    const LogSession *outgoingSession = mSession;
    for (auto &tab : mTabs)
    {
        if (tab != nullptr && tab->session.data() == outgoingSession)
        {
            QWidget *focused = QApplication::focusWidget();
            if (focused != nullptr && tab->view != nullptr && tab->view->isAncestorOf(focused))
            {
                tab->lastFocus = focused;
            }
            break;
        }
    }

    // (2) Re-point aliases at the new tab's session + view.
    // Shared docks bind directly to the incoming context; each Bind
    // saves outgoing state. Skipping an unbound intermediate keeps
    // hidden docks from walking the outgoing model.
    mSessionConnections.Clear();
    SetActiveSessionAliases(newSession, newView);
    InstallActiveSessionConnections();

    // (3) Refresh shell-owned UI mirrors from the new active session.
    ShowStateOfActiveSession();
    SyncConfigurationUi(newSession);
    mProgress->SetActiveSession(newSession);

    // (4) Restore focus. Prefer the tab's last-known focus widget;
    // fall back to the table view so keyboard nav is immediate.
    QWidget *focusTarget = record->lastFocus.data();
    if (focusTarget == nullptr && record->view != nullptr)
    {
        focusTarget = record->view->TableView();
    }
    if (focusTarget != nullptr)
    {
        focusTarget->setFocus(Qt::OtherFocusReason);
    }

    ApplyPendingPresentation(newSession);
}

void MainWindow::RefreshTabChrome(const LogSession *session)
{
    if (mTabWidget == nullptr || session == nullptr)
    {
        return;
    }
    const int index = TabIndexForSession(session->InstanceId());
    if (index < 0)
    {
        return;
    }

    // Derive tab chrome from the owning session, including background state.
    const SessionPresentationSnapshot snapshot = session->PresentationSnapshot();

    QString label = snapshot.shortLabel;
    if (label.isEmpty())
    {
        label = tr("Untitled");
    }

    // Non-color-only indicators keep status visible without colour.
    // Operation words are part of the tab text so assistive
    // technology can announce them; glyphs may prefix the label.
    const std::uint32_t ops = snapshot.operations;
    QString prefix;
    QString operationWord;
    if ((ops & static_cast<std::uint32_t>(SessionOperationState::Failed)) != 0)
    {
        prefix = QStringLiteral("\u26A0 "); // Warning: queued failure.
        operationWord = tr("Failed");
    }
    else if ((ops & static_cast<std::uint32_t>(SessionOperationState::Disconnected)) != 0)
    {
        prefix = QStringLiteral("\u2205 "); // Empty set: disconnected placeholder.
        operationWord = tr("Disconnected");
    }
    else if ((ops & static_cast<std::uint32_t>(SessionOperationState::Listening)) != 0)
    {
        prefix = QStringLiteral("\u25cb "); // White circle: listener open, no sender yet.
        operationWord = tr("Listening");
    }
    else if ((ops & static_cast<std::uint32_t>(SessionOperationState::Paused)) != 0)
    {
        prefix = QStringLiteral("\u23F8 "); // Pause: user paused live-tail.
        operationWord = tr("Paused");
    }
    else if ((ops & static_cast<std::uint32_t>(SessionOperationState::Ingesting)) != 0)
    {
        prefix = QStringLiteral("\u25B6 "); // Play triangle: live-tail / network producer active.
        operationWord = tr("Ingesting");
    }
    else if ((ops & static_cast<std::uint32_t>(SessionOperationState::Decompressing)) != 0)
    {
        prefix = QStringLiteral("\u21BB "); // Circular arrow: decompressing.
        operationWord = tr("Decompressing");
    }
    else if ((ops & static_cast<std::uint32_t>(SessionOperationState::Exporting)) != 0)
    {
        prefix = QStringLiteral("\u21E7 "); // Upwards arrow: exporting.
        operationWord = tr("Exporting");
    }
    else if ((ops & static_cast<std::uint32_t>(SessionOperationState::Parsing)) != 0)
    {
        prefix = QStringLiteral("\u2026 "); // Ellipsis: parsing static open.
        operationWord = tr("Parsing");
    }
    else if ((ops & static_cast<std::uint32_t>(SessionOperationState::SourceWaiting)) != 0)
    {
        prefix = QStringLiteral("\u29D6 "); // Hourglass-ish: source waiting.
        operationWord = tr("Waiting");
    }

    QString suffix;
    if (session->HasUnsavedChanges())
    {
        suffix = QStringLiteral(" \u25CF"); // Bullet: unsaved filter/sort/column changes.
    }
    if (snapshot.errorCount > 0)
    {
        // Trailing exclamation for parse errors so screen readers
        // announce it even without the tooltip.
        suffix += QStringLiteral(" !");
    }

    QString tabText = prefix + label;
    if (!operationWord.isEmpty())
    {
        tabText += QStringLiteral(" \u2014 ");
        tabText += operationWord;
    }
    tabText += suffix;
    mTabWidget->setTabText(index, logapp::LiteralMenuText(tabText));

    QString tooltip = snapshot.tooltip;
    if (tooltip.isEmpty())
    {
        tooltip = label;
    }
    tooltip += QLatin1Char('\n');
    tooltip += snapshot.statusSummary.isEmpty() ? tr("Idle") : snapshot.statusSummary;
    if (session->HasUnsavedChanges())
    {
        tooltip += QLatin1Char('\n');
        tooltip += tr("Unsaved changes");
    }
    if (snapshot.errorCount > 0)
    {
        tooltip += QLatin1Char('\n');
        tooltip += tr("%n parse error(s)", nullptr, static_cast<int>(snapshot.errorCount));
    }
    if (const std::size_t dropped = session->NetworkDroppedBytes(); dropped > 0)
    {
        tooltip += QLatin1Char('\n');
        tooltip +=
            tr("%1 bytes dropped. %2")
                .arg(QLocale::system().toString(static_cast<qlonglong>(dropped)), LogSession::NetworkDropExplanation());
    }
    mTabWidget->setTabToolTip(index, tooltip);

    // QTabBar exposes visible tab text to accessibility; Qt has no per-tab name setter.

    UpdateTabStripVisibility();
}

void MainWindow::UpdateTabStripVisibility()
{
    mTabWidget->tabBar()->setVisible(mTabRenameEditor != nullptr || !OnlyTabIsBlank());
}

bool MainWindow::OnlyTabIsBlank() const
{
    if (mTabs.size() != 1)
    {
        return false;
    }
    const LogSession *session = SessionAtTab(0);
    return session != nullptr && session->IsBlank() && !session->HasUnsavedChanges() &&
           session->PresentationSnapshot().shortLabel.isEmpty();
}

void MainWindow::StartTabRename(int index)
{
    if (mTabWidget == nullptr || index < 0 || index >= mTabWidget->count())
    {
        return;
    }
    const LogSession *session = SessionAtTab(index);
    QTabBar *bar = mTabWidget->tabBar();
    if (session == nullptr || bar == nullptr)
    {
        return;
    }
    if (mTabRenameEditor != nullptr)
    {
        if (mTabRenameIndex == index)
        {
            mTabRenameEditor->setFocus(Qt::OtherFocusReason);
            mTabRenameEditor->selectAll();
            return;
        }
        FinishTabRename(false);
    }

    QString seed = session->CustomTabLabel();
    if (seed.isEmpty())
    {
        seed = session->PresentationSnapshot().shortLabel;
    }
    if (seed.isEmpty())
    {
        seed = tr("Untitled");
    }

    if (bar->isHidden())
    {
        // Lay the strip out now, because the editor takes its geometry from the tab.
        bar->show();
        QCoreApplication::sendPostedEvents(mTabWidget, QEvent::LayoutRequest);
    }

    auto *editor = new QLineEdit(bar);
    editor->setObjectName(QStringLiteral("tabRenameEditor"));
    editor->setMaxLength(LogSession::MAX_TAB_LABEL_LENGTH);
    editor->setFont(bar->font());
    editor->setText(seed);
    editor->setGeometry(bar->tabRect(index));
    editor->setClearButtonEnabled(true);
    editor->installEventFilter(this);
    mTabRenameEditor = editor;
    mTabRenameIndex = index;
    mTabRenameSeed = std::move(seed);
    connect(editor, &QLineEdit::editingFinished, this, [this]() { FinishTabRename(true); });
    editor->show();
    editor->setFocus(Qt::OtherFocusReason);
    editor->selectAll();
}

void MainWindow::FinishTabRename(bool commit)
{
    QLineEdit *editor = mTabRenameEditor.data();
    const int index = mTabRenameIndex;
    mTabRenameEditor.clear();
    mTabRenameIndex = -1;
    if (editor == nullptr)
    {
        return;
    }
    editor->disconnect();
    const QString text = editor->text();
    editor->hide();
    editor->deleteLater();
    // Losing focus also commits, so an untouched name must not turn "Untitled" into a custom title.
    if (commit && text != mTabRenameSeed)
    {
        ApplyCustomTabLabel(index, text);
    }
    UpdateTabStripVisibility();
}

// Mutates the hosted session; `const` would hide that from the window API.
// NOLINTNEXTLINE(readability-make-member-function-const)
void MainWindow::ApplyCustomTabLabel(int index, QString label)
{
    LogSession *session = SessionAtTab(index);
    if (session == nullptr)
    {
        return;
    }
    label = std::move(label).trimmed();
    if (label.size() > LogSession::MAX_TAB_LABEL_LENGTH)
    {
        label.truncate(LogSession::MAX_TAB_LABEL_LENGTH);
    }
    session->SetCustomTabLabel(std::move(label));
}

void MainWindow::InstallActiveSessionConnections()
{
    // These connections show the selected tab and carry the actions of the user to it. What happens in a session on its
    // own is handled by LogSession, and what a hidden tab must still tell the window is connected in
    // InstallPerTabPersistentConnections.
    //
    // Add every connection to mSessionConnections, so that switching tabs removes them all. The slots may use mModel,
    // mTableView and the other aliases, because SetActiveSessionAliases runs first.
    if (mSession == nullptr || mModel == nullptr || mSessionView == nullptr || mTableView == nullptr ||
        mSortFilterProxyModel == nullptr || mOverviewRailModel == nullptr || mOverviewRailWidget == nullptr)
    {
        return;
    }

    mStatusPanel->Bind(mSession);
    mStreamControls->Bind(mSession, mSessionView);
    mFindController->Bind(mSession, mSessionView);
    mFilterController->Bind(mSession);
    mColumnMenus->Bind(mSession, mSessionView);
    mDocks->Bind(mSession, mSessionView);
    mRowActions->Bind(mSession, mSessionView);
    mExportActions->Bind(mSession, mSessionView);
    mHighlightRules->Bind(mSession);

    // --- View / rail / progress ----------------------------------------
    mSessionConnections += connect(
        mOverviewRailWidget, &OverviewRailWidget::proxyRowClicked, mSessionView, &LogSessionView::ScrollToProxyRow
    );
    mSessionConnections += connect(mSessionView, &LogSessionView::rowNotVisible, this, [this]() {
        statusBar()->showMessage(tr("Row is not currently visible."), STATUS_MESSAGE_TIMEOUT_MS);
    });
    mSessionConnections +=
        connect(mSessionView, &LogSessionView::statusMessageRequested, this, [this](const QString &message) {
            statusBar()->showMessage(message, STATUS_MESSAGE_TIMEOUT_MS);
        });
    // --- Shell action -> view-owned table (Copy, follow-tail toggle,
    // anchor color hotkeys, clear-anchor, jump-to-tail pill,
    // double-click details) --------------------------------------------
    mSessionConnections +=
        connect(ui->actionCopy, &QAction::triggered, mTableView, &LogTableView::CopySelectedRowsToClipboard);
}

void MainWindow::AggregateWindowModified()
{
    // A dirty background session still marks the containing window modified.
    bool anyDirty = false;
    for (const LogSession *session : hostedSessions())
    {
        if (session != nullptr && session->HasUnsavedChanges())
        {
            anyDirty = true;
            break;
        }
    }
    setWindowModified(anyDirty);
}

namespace
{
// Accept only payloads containing local file URLs.
bool MimeHasLocalFileUrl(const QMimeData *mime)
{
    if (mime == nullptr || !mime->hasUrls())
    {
        return false;
    }
    const QList<QUrl> urls = mime->urls();
    if (urls.isEmpty())
    {
        return false;
    }
    return urls.first().isLocalFile();
}
} // namespace

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (MimeHasLocalFileUrl(event->mimeData()))
    {
        event->acceptProposedAction();
    }
}

void MainWindow::dragMoveEvent(QDragMoveEvent *event)
{
    if (MimeHasLocalFileUrl(event->mimeData()))
    {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    const QMimeData *mimeData = event->mimeData();

    if (!mimeData->hasUrls())
    {
        return;
    }

    const QList<QUrl> urlList = mimeData->urls();
    if (urlList.isEmpty())
    {
        return;
    }

    QStringList files;
    files.reserve(urlList.size());
    for (const QUrl &url : urlList)
    {
        files.append(url.toLocalFile());
    }

    // Mirror `OpenFiles`: Shift forces Replace; default Appends
    // onto the active session. The dispatcher classifies each path
    // and lets a configuration with logs replace the session.
    const bool forceReplace = event->modifiers().testFlag(Qt::ShiftModifier);
    DispatchMixedOpenInput(files, forceReplace ? OpenMode::Replace : OpenMode::Append);

    event->acceptProposedAction();
}

#ifdef LOGAPP_BUILD_TESTING
void MainWindow::DropFilesForTest(const QStringList &files, Qt::KeyboardModifiers modifiers)
{
    QMimeData mime;
    QList<QUrl> urls;
    urls.reserve(files.size());
    for (const QString &path : files)
    {
        urls.append(QUrl::fromLocalFile(path));
    }
    mime.setUrls(urls);
    constexpr qreal SYNTHETIC_DROP_POSITION = 8.0;
    QDropEvent event(
        QPointF(SYNTHETIC_DROP_POSITION, SYNTHETIC_DROP_POSITION), Qt::CopyAction, &mime, Qt::LeftButton, modifiers
    );
    dropEvent(&event);
}
#endif

bool MainWindow::event(QEvent *event)
{
    switch (event->type())
    {
    case QEvent::ApplicationPaletteChange:
    case QEvent::ThemeChange:
    {
        // The desktop may have changed between light and dark. The theme sets a palette too, which must not come back
        // here.
        if (mServices.theme != nullptr && !mServices.theme->IsApplyingTheme())
        {
            mServices.theme->Reevaluate();
        }
        break;
    }
    default:
        break;
    }
    return QMainWindow::event(event);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (event == nullptr)
    {
        return QMainWindow::eventFilter(watched, event);
    }

    if (mTabWidget != nullptr && watched == mTabWidget->tabBar() &&
        (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress))
    {
        auto *keyEvent = static_cast<QKeyEvent *>(event); // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
        if (keyEvent->key() == Qt::Key_F2 && keyEvent->modifiers() == Qt::NoModifier)
        {
            // Keep window-scope jump-to-anchor when the table has
            // focus; F2 here only when the tab strip is the target.
            event->accept();
            if (event->type() == QEvent::KeyPress)
            {
                StartTabRename(mTabWidget->currentIndex());
            }
            return true;
        }
    }

    if (watched == mTabRenameEditor.data() && event->type() == QEvent::KeyPress)
    {
        auto *keyEvent = static_cast<QKeyEvent *>(event); // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
        if (keyEvent->key() == Qt::Key_Escape)
        {
            FinishTabRename(false);
            return true;
        }
        if (keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter)
        {
            FinishTabRename(true);
            return true;
        }
    }

    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::NewWindow()
{
    if (mServices.history == nullptr)
    {
        // No-history mode (test fixture / ad-hoc instance).
        return;
    }

    // Top-level peer with `WA_DeleteOnClose` so Qt owns lifetime.
    auto *child = new MainWindow(mServices);
    child->setAttribute(Qt::WA_DeleteOnClose);
    emit windowOpened(child);
    child->show();
    child->raise();
    child->activateWindow();
}

void MainWindow::RebuildRecentSessionsMenu()
{
    if (ui->menuRecentSessions == nullptr)
    {
        return;
    }

    ui->menuRecentSessions->clear();

    if (mServices.history == nullptr)
    {
        QAction *placeholder = ui->menuRecentSessions->addAction(QStringLiteral("(history unavailable)"));
        placeholder->setEnabled(false);
        return;
    }

    const QList<RecentSessionEntry> entries = mServices.history->List();
    if (entries.isEmpty())
    {
        QAction *placeholder = ui->menuRecentSessions->addAction(QStringLiteral("(no recent sessions)"));
        placeholder->setEnabled(false);
        return;
    }

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (const RecentSessionEntry &entry : entries)
    {
        QString label = entry.label;
        if (label.isEmpty())
        {
            label = entry.uuid;
        }
        QAction *action = ui->menuRecentSessions->addAction(logapp::LiteralMenuText(label));
        // Tooltip: primary locator + file count + relative
        // timestamp so siblings with the same label stay
        // distinguishable.
        QString tooltip = entry.primaryLocator;
        if (entry.fileCount > 1)
        {
            tooltip += QStringLiteral(" (+ %1 more)").arg(entry.fileCount - 1);
        }
        const QString relativeTimestamp = FormatRelativeTimestamp(entry.timestampMsEpoch, nowMs);
        if (!relativeTimestamp.isEmpty())
        {
            if (!tooltip.isEmpty())
            {
                tooltip += QStringLiteral("\n");
            }
            tooltip += relativeTimestamp;
        }
        if (!tooltip.isEmpty())
        {
            action->setToolTip(tooltip);
        }
        const QString uuid = entry.uuid;
        connect(action, &QAction::triggered, this, [this, uuid]() { OpenRecentSession(uuid); });
    }

    ui->menuRecentSessions->addSeparator();
    const QAction *clearAction = ui->menuRecentSessions->addAction(QStringLiteral("Clear Recent Sessions"));
    // `menuRecentSessions->clear()` at the top of the next rebuild
    // deletes these QActions and severs the connections; no manual
    // cleanup needed.
    connect(clearAction, &QAction::triggered, this, [this]() {
        if (mServices.history != nullptr)
        {
            mServices.history->Clear();
            // "Clear history" wipes the store, not live sessions;
            // sibling windows will re-populate on their next save.
            mSession->DetachAutoSaveUuid();
        }
    });
}

void MainWindow::OpenFilesForCli(const QStringList &files)
{
    if (files.isEmpty())
    {
        return;
    }
    // Always Append on the CLI / forward path so a user dragging
    // multiple files onto the binary in one go doesn't have each
    // clobber the previous. On empty-session start Append behaves
    // like a fresh open.
    const MixedInputResult result = DispatchMixedOpenInput(files, OpenMode::Append);

    // A configuration that names no log files applies columns / filters
    // but streams no rows, so surface a status-bar hint. We name the path
    // the dispatcher actually treated as the configuration (it may
    // not be `files.front()`).
    if (result.outcome == MixedInputDispatch::AppliedConfigOnly)
    {
        const QString message =
            tr("Loaded '%1' as a configuration. Open log files (File -> Open...) to populate the view.")
                .arg(result.appliedConfigPath);
        statusBar()->showMessage(message, STATUS_MESSAGE_TIMEOUT_MS);
        qInfo().noquote() << "OpenFilesForCli:" << message;
    }
    else if (result.outcome == MixedInputDispatch::AppliedConfigThenLogs)
    {
        // Same hint for the mixed branch -- helpful when the first
        // log file is large and rows take a moment to appear.
        const QString message =
            tr("Loaded '%1' as a configuration; streaming queued log files into it.").arg(result.appliedConfigPath);
        statusBar()->showMessage(message, STATUS_MESSAGE_TIMEOUT_MS);
        qInfo().noquote() << "OpenFilesForCli:" << message;
    }
}

void MainWindow::RestoreLastSessionFromPath(const QString &jsonPath)
{
    if (jsonPath.isEmpty() || !QFileInfo::exists(jsonPath))
    {
        return;
    }
    std::optional<loglib::LogConfiguration> session = ReadConfiguration(jsonPath);
    if (!session.has_value())
    {
        return;
    }
    // Only a file of the history has an id. Any other file is opened like a session that the user saved.
    const QFileInfo info(jsonPath);
    const QString stem = info.completeBaseName();
    const bool isFromHistory = mServices.history != nullptr && !QUuid::fromString(stem).isNull() &&
                               info.absoluteDir() == QDir(mServices.history->SessionsDir());
    mSession->Loader()->OpenSession(std::move(*session), jsonPath, isFromHistory ? stem : QString{});
}

void MainWindow::OpenRecentSession(const QString &uuid)
{
    if (mServices.history == nullptr || uuid.isEmpty())
    {
        return;
    }

    const QString jsonPath = mServices.history->PathForUuid(uuid);
    if (!QFileInfo::exists(jsonPath))
    {
        // Entry evicted (or backing JSON unlinked by a sibling)
        // between menu rebuild and click. Drop the dangling entry.
        mServices.prompts.Show(
            this,
            UserPrompts::Severity::Warning,
            QStringLiteral("Recent Session Unavailable"),
            QStringLiteral("The JSON for this recent session has been removed. Dropping it from the list.")
        );
        mServices.history->Remove(uuid);
        return;
    }

    loglib::LogConfiguration parsed;
    try
    {
        parsed = loglib::LoadConfiguration(logapp::QStringToFsPath(jsonPath));
    }
    catch (const std::exception &e)
    {
        mServices.prompts.Show(
            this,
            UserPrompts::Severity::Warning,
            QStringLiteral("Cannot Open Recent Session"),
            QStringLiteral("Failed to parse '%1':\n%2\n\nDropping this entry from Recent Sessions.")
                .arg(jsonPath, QString::fromStdString(e.what()))
        );
        if (logapp::LooksLikeUuid(uuid))
        {
            mServices.history->Remove(uuid);
        }
        return;
    }

    OpenParsedSession(uuid, std::move(parsed), /*informIfNonFile=*/true, jsonPath);
}

void MainWindow::OpenSessionFromJson(const QString &uuid, const QString &jsonPath, bool informIfNonFile)
{
    if (jsonPath.isEmpty() || !QFileInfo::exists(jsonPath))
    {
        return;
    }

    loglib::LogConfiguration parsed;
    try
    {
        parsed = loglib::LoadConfiguration(logapp::QStringToFsPath(jsonPath));
    }
    catch (const std::exception &)
    {
        return;
    }

    OpenParsedSession(uuid, std::move(parsed), informIfNonFile, jsonPath);
}

QString MainWindow::RestoreHostedTabFromJson(const QString &uuid, const QString &jsonPath, bool wasLiveTail)
{
    if (mSession == nullptr)
    {
        return tr("No session is selected.");
    }
    if (jsonPath.isEmpty() || !QFileInfo::exists(jsonPath))
    {
        return tr("The saved session file is missing.");
    }

    loglib::LogConfiguration parsed;
    try
    {
        parsed = loglib::LoadConfiguration(logapp::QStringToFsPath(jsonPath));
    }
    catch (const std::exception &e)
    {
        return QString::fromUtf8(e.what());
    }

    if (wasLiveTail)
    {
        mSession->Loader()->ContinueLiveTail(std::move(parsed), jsonPath);
    }
    else
    {
        mSession->Loader()->OpenSession(std::move(parsed), jsonPath, uuid);
    }
    return {};
}

void MainWindow::OpenParsedSession(
    const QString &uuid, loglib::LogConfiguration parsed, bool informIfNonFile, const QString &configPath
)
{
    if (ActiveTabIsEmpty())
    {
        // It can still have filters or highlight rules that the user made.
        if (!PrepareSessionClose(mSession))
        {
            return;
        }
        mSession->Clear();
    }
    else
    {
        AddNewTab(/*makeActive=*/true);
    }
    ReplaceTabWithSession(std::move(parsed), configPath, uuid, informIfNonFile);
}

void MainWindow::NewSession()
{
    if (PrepareSessionClose(mSession))
    {
        mSession->Clear();
    }
}

void MainWindow::OpenFiles()
{
    // Sample modifier state before the modal: `keyboardModifiers()`
    // after the dialog reports whatever is held *now*, almost never
    // what the user held on menu activation.
    const bool forceReplace = QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier);

    const QStringList files = mServices.prompts.ChooseFilesToOpen(
        this, {.title = tr("Select Log Files"), .folder = remembered::OpenFolder(), .filter = OpenLogsFilter()}
    );
    if (files.isEmpty())
    {
        return;
    }
    remembered::RememberOpenFolderOf(files.first());

    DispatchMixedOpenInput(files, forceReplace ? OpenMode::Replace : OpenMode::Append);
}

void MainWindow::UndoRotationExpansion()
{
    SessionLoader *const loader = mSession->Loader();
    // A live tail saves its session by itself before it is replaced.
    if (!loader->WasLiveTailBeforeRotation() && !PrepareSessionClose(mSession))
    {
        return;
    }
    loader->UndoRotatedFiles();
}

void MainWindow::SyncRotationHistoryActions()
{
    // The menu is built after the first session.
    if (mActionAutoDetectRotationHistory == nullptr || mActionUndoRotationExpansion == nullptr)
    {
        return;
    }
    const QSignalBlocker blocker(mActionAutoDetectRotationHistory);
    mActionAutoDetectRotationHistory->setChecked(mSession->EffectiveAutoDetectRotationHistory());
    mActionUndoRotationExpansion->setEnabled(!mSession->Loader()->FilesBeforeRotation().isEmpty());
}

void MainWindow::SetRotationHistoryLaunchOverride(bool disable)
{
    mSession->SetDisableRotationHistoryOverride(disable);
    SyncRotationHistoryActions();
}

void MainWindow::OnRotationHistoryPrefToggled(bool enabled)
{
    mServices.settings.SetAutoDetectRotatedHistory(enabled);
    // A tab can differ from the preference, because of the command line or because it was restored without its rotated
    // files. Then the preference may not change at all, but the user still wants the tabs to follow the new choice.
    for (LogSession *session : hostedSessions())
    {
        session->ApplyRotationHistoryPreference(enabled);
    }
    SyncRotationHistoryActions();
}

std::optional<MainWindow::MixedInputDispatch> MainWindow::OpenSessionWithItsLogs(const QString &path, OpenMode logMode)
{
    loglib::LogConfiguration parsed;
    try
    {
        parsed = loglib::LoadConfiguration(logapp::QStringToFsPath(path));
    }
    catch (const std::exception &)
    {
        // The caller treats the file as a configuration next and reports what is wrong with it.
        return std::nullopt;
    }
    const loglib::SourceDescriptor *files = FileSourceOf(parsed.source);
    if (files == nullptr)
    {
        return std::nullopt;
    }
    // The logs are open in this tab already, so the view can be applied to the rows that are there.
    // Rows of a live tail do not count, as the anchors of the session would mark other lines there.
    const bool hasRows = mModel->rowCount() > 0 || mSession->IsSessionActive();
    const bool isLiveTail = mSession->EffectiveTerminalMode() == LogSession::Mode::LiveTail;
    if (hasRows && !isLiveTail && NamesSameFiles(mSession->CurrentSource(), parsed.source))
    {
        return std::nullopt;
    }

    if (!ConfirmNetworkFiles(*files))
    {
        return MixedInputDispatch::Cancelled;
    }
    if (logMode == OpenMode::Replace)
    {
        if (!PrepareSessionClose(mSession))
        {
            return MixedInputDispatch::Cancelled;
        }
        ReplaceTabWithSession(std::move(parsed), path, /*uuid=*/{}, /*informIfNonFile=*/true);
    }
    else
    {
        OpenParsedSession(QString(), std::move(parsed), /*informIfNonFile=*/true, path);
    }
    return MixedInputDispatch::OpenedSession;
}

bool MainWindow::ConfirmNetworkFiles(const loglib::SourceDescriptor &source)
{
    const QStringList files = NetworkFilesOf(source);
    if (files.isEmpty())
    {
        return true;
    }
    // Windows signs in to the other computer as soon as a file there is opened, so a session file that someone else
    // sent must not do that on its own.
    const UserPrompts::Answer answer = mServices.prompts.Ask(
        this,
        {
            .title = tr("Open Session"),
            .text = tr("This session opens files from another computer. Open them?"),
            .explanation = files.first(),
            .details = files.size() > 1 ? files.join(QLatin1Char('\n')) : QString(),
            .accept = tr("Open"),
        }
    );
    return answer == UserPrompts::Answer::Accept;
}

void MainWindow::ReplaceTabWithSession(
    loglib::LogConfiguration session, const QString &path, const QString &uuid, bool informIfNonFile
)
{
    const bool wasStream = loglib::HasLocators(session.source) && FileSourceOf(session.source) == nullptr;
    mSession->Loader()->OpenSession(std::move(session), path, uuid);
    if (!wasStream || !informIfNonFile)
    {
        return;
    }
    if (SavesColumnsOnly(*mSession))
    {
        mServices.prompts.Show(
            this,
            UserPrompts::Severity::Information,
            tr("Standard Input Session"),
            tr("This saved session includes a stdin source; the columns and filters have been restored, but stdin "
               "cannot be reopened. Relaunch with `-` or `--stdin` to read from a new pipe.")
        );
        return;
    }
    mServices.prompts.Show(
        this,
        UserPrompts::Severity::Information,
        tr("Network Stream Session"),
        tr("This session was a network stream; the columns and filters have been restored, but the producer must be "
           "re-bound manually via 'Open Network Stream...'.")
    );
}

MainWindow::MixedInputResult MainWindow::DispatchMixedOpenInput(const QStringList &files, OpenMode logMode)
{
    const SortedInputFiles input = SortInputFiles(files);

    if (input.configurations.size() > 1)
    {
        // Applying only one of them would silently ignore the others.
        mServices.prompts.Show(
            this,
            UserPrompts::Severity::Warning,
            tr("Multiple Configurations Selected"),
            tr("Found %n configuration file(s) in the input. Drop or open exactly one configuration "
               "file alongside your log files.\n\nConfigurations:\n%1",
               nullptr,
               static_cast<int>(input.configurations.size()))
                .arg(input.configurations.join(QChar('\n')))
        );
        return {.outcome = MixedInputDispatch::RejectedMultiConfig, .appliedConfigPath = {}};
    }
    if (input.configurations.isEmpty())
    {
        return {
            .outcome =
                OpenLogs(input.logs, logMode) ? MixedInputDispatch::QueuedLogsOnly : MixedInputDispatch::Cancelled,
            .appliedConfigPath = {},
        };
    }

    const QString &path = input.configurations.front();
    if (input.logs.isEmpty())
    {
        if (const std::optional<MixedInputDispatch> opened = OpenSessionWithItsLogs(path, logMode); opened.has_value())
        {
            return {.outcome = *opened, .appliedConfigPath = {}};
        }
        // The parser that runs was set up for the current columns.
        if (mSession->IsSessionActive())
        {
            statusBar()->showMessage(
                tr("'%1' was not applied, because this tab is still reading its log. Stop the stream or wait for the "
                   "file to load first.")
                    .arg(QFileInfo(path).fileName()),
                STATUS_MESSAGE_TIMEOUT_MS
            );
            return {.outcome = MixedInputDispatch::RejectedConfigWhileStreaming, .appliedConfigPath = {}};
        }
    }

    std::optional<loglib::LogConfiguration> configuration = ReadConfiguration(path);
    if (!configuration.has_value())
    {
        return {.outcome = MixedInputDispatch::QueuedLogsOnly, .appliedConfigPath = {}};
    }
    if (input.logs.isEmpty())
    {
        mSession->Loader()->ApplyConfiguration(std::move(*configuration), path);
        return {.outcome = MixedInputDispatch::AppliedConfigOnly, .appliedConfigPath = path};
    }
    if (!PrepareSessionClose(mSession))
    {
        return {.outcome = MixedInputDispatch::Cancelled, .appliedConfigPath = {}};
    }
    mSession->Loader()->ReplaceWithFiles(std::move(*configuration), path, input.logs);
    return {.outcome = MixedInputDispatch::AppliedConfigThenLogs, .appliedConfigPath = path};
}

bool MainWindow::OpenLogs(const QStringList &files, OpenMode mode)
{
    // Dropping something that is not a file must not empty the tab.
    if (files.isEmpty())
    {
        return true;
    }
    if (mode == OpenMode::Append && !mSession->IsLiveTailSession())
    {
        mSession->Loader()->OpenFiles(files);
        return true;
    }
    // A stream has one source, so files always replace it.
    if (!PrepareSessionClose(mSession))
    {
        return false;
    }
    mSession->Loader()->ReplaceWithFiles(files);
    return true;
}

#ifdef LOGAPP_BUILD_TESTING
void MainWindow::StartNetworkStreamForTest(const NetworkStreamDialog::Config &cfg, std::size_t maxQueueBytes)
{
    StartNetworkStream(cfg, maxQueueBytes);
}

#endif

void MainWindow::ShowFailure(LogSession *session, const QString &title, const QString &message)
{
    if (session != mSession)
    {
        // A dialog about a tab that is not selected would be confusing.
        session->QueueFailureNotice(title, message);
    }
    else
    {
        mServices.prompts.Show(this, UserPrompts::Severity::Warning, title, message);
    }
}

void MainWindow::OpenLogStream()
{
    const QString file = mServices.prompts.ChooseFileToOpen(
        this,
        {
            .title = tr("Open Log Stream..."),
            .folder = remembered::OpenFolder(),
            .filter = tr("Structured Logs (*.json *.jsonl *.ndjson *.logfmt *.csv *.log *.txt);;All Files (*.*)"),
        }
    );
    if (file.isEmpty())
    {
        return;
    }
    remembered::RememberOpenFolderOf(file);
    // A stream that replaced the open log without asking would be a nasty surprise.
    EnsureFreshActiveTab();
    mSession->Loader()->OpenLiveTail(file);
}

#ifdef LOGAPP_BUILD_TESTING
void MainWindow::OpenLogStreamForTest(const QString &filePath)
{
    if (!filePath.isEmpty())
    {
        mSession->Loader()->OpenLiveTail(filePath);
    }
}
#endif

void MainWindow::OpenStdinStream()
{
    // Someone would have to type the log into a terminal, so refuse it instead of opening a stream that never starts.
    if (loglib::IsStdinInteractive())
    {
        const QString message =
            tr("Standard input is a terminal, not a pipe or a redirected file. "
               "Pipe log data into the viewer (e.g. `mysvc | StructuredLogViewer -`) or redirect "
               "from a file (`StructuredLogViewer --stdin < mylog.log`).");
        mSession->ReportErrors(tr("Error Opening Standard Input"), MessagesAsParseErrors({message.toStdString()}));
        return;
    }

    // Standard input wins over files from the same command line, so it also takes a tab that is still opening one.
    const bool reusesTab = HasNothingLoaded(*mSession);
    const bool opened = OpenLiveStream(
        reusesTab,
        [](const jspdlog::json_logger &logger) { return OpenStandardInput(logger); },
        tr("Error Opening Standard Input"),
        tr("Failed to attach to stdin")
    );
    if (opened)
    {
        statusBar()->showMessage(
            tr("Reading from standard input. This session will not be added to Recent Sessions."),
            STATUS_MESSAGE_TIMEOUT_MS
        );
    }
}

void MainWindow::OpenNetworkStream()
{
    NetworkStreamDialog dialog(mServices.templates, this);
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }
    StartNetworkStream(dialog.Configuration(), std::nullopt);
}

void MainWindow::StartNetworkStream(const NetworkStreamDialog::Config &cfg, std::optional<std::size_t> maxQueueBytes)
{
    OpenLiveStream(
        ActiveTabIsEmpty(),
        [&](const jspdlog::json_logger &logger) { return OpenNetworkListener(cfg, maxQueueBytes, logger); },
        tr("Error Opening Network Stream"),
        tr("Failed to start network listener on %1:%2").arg(cfg.bindAddress, QString::number(cfg.port))
    );
}

bool MainWindow::OpenLiveStream(
    bool reusesTab,
    const std::function<LiveStream(const jspdlog::json_logger &)> &open,
    const QString &errorTitle,
    const QString &errorText
)
{
    // Open the source first, so that a failure neither empties a tab nor adds one. The logger of the source already
    // names the session that is going to show it.
    const SessionInstanceId id = reusesTab ? mSession->InstanceId() : SessionInstanceId::Next();
    LiveStream stream;
    try
    {
        stream = open(mServices.loggers.loglib.with({loglib::field::SESSION, id.value()}));
    }
    catch (const std::exception &e)
    {
        const QString message = errorText + QStringLiteral(": ") + QString::fromUtf8(e.what());
        mServices.loggers.app.warn(std::runtime_error(message.toStdString()), "opening the stream failed");
        mSession->ReportErrors(errorTitle, MessagesAsParseErrors({message.toStdString()}));
        return false;
    }
    if (!reusesTab)
    {
        AddNewTab(/*makeActive=*/true, id);
    }
    mSession->Loader()->OpenLiveStream(std::move(stream));
    return true;
}

void MainWindow::SyncConfigurationUi(const LogSession *session)
{
    // The parser reads a copy of the columns, so they and what is saved about them are locked while a session runs.
    const bool enabled = !session->IsSessionActive();
    if (session == mSession)
    {
        ui->actionLoadConfiguration->setEnabled(enabled);
        ui->actionSaveConfiguration->setEnabled(enabled);
        ui->actionSaveSession->setEnabled(enabled);
        ui->actionPreferences->setEnabled(enabled);
    }
}

void MainWindow::ShowShortcutsDialog()
{
    if (mShortcutsDialog.isNull())
    {
        mShortcutsDialog = new ShortcutsDialog(this, this);
        mShortcutsDialog->setAttribute(Qt::WA_DeleteOnClose, false);
    }
    mShortcutsDialog->show();
    mShortcutsDialog->raise();
    mShortcutsDialog->activateWindow();
}

void MainWindow::SaveWindowChrome() const
{
    remembered::SaveWindowChrome({.geometry = saveGeometry(), .dockState = saveState()});
}

void MainWindow::RestoreWindowChrome()
{
    const auto [geometry, dockState] = remembered::LoadWindowChrome();
    ApplyWindowChrome(geometry, dockState);
}

void MainWindow::ApplyWindowChrome(const QByteArray &geometry, const QByteArray &dockState)
{
    const bool wasVisible = isVisible();
    const bool updatesWereEnabled = updatesEnabled();
    setUpdatesEnabled(false);
    if (wasVisible)
    {
        hide();
    }

    if (!geometry.isEmpty())
    {
        (void)restoreGeometry(geometry);
    }

    bool restoredDocks = false;
    if (!dockState.isEmpty())
    {
        restoredDocks = restoreState(dockState);
    }
    if (!restoredDocks)
    {
        mDocks->ArrangeByDefault();
    }

    if (wasVisible)
    {
        show();
    }
    setUpdatesEnabled(updatesWereEnabled);
}

void MainWindow::UpdateWindowTitle()
{
    logapp::ShowWindowTitle(*this, *mSession);
    AggregateWindowModified();
}

void MainWindow::PostStatusMessage(const QString &message, int timeoutMs)
{
    PostStatusMessage(mSession, message, timeoutMs);
}

void MainWindow::PostStatusMessage(LogSession *origin, const QString &message, int timeoutMs)
{
    // Background origins queue the toast until that tab is selected.
    if (origin != nullptr && origin != mSession)
    {
        origin->QueueStatusMessage(message, timeoutMs);
        return;
    }
    statusBar()->showMessage(message, timeoutMs);
}

void MainWindow::BuildMainToolbar()
{
    mMainToolbar = new MainToolbar(
        {.open = ui->actionOpen,
         .openLogStream = ui->actionOpenLogStream,
         .openNetworkStream = ui->actionOpenNetworkStream,
         .addFilter = ui->actionAddFilter,
         .clearFilters = ui->actionClearAllFilters,
         .sortBy = ui->actionSortBy,
         .clearSort = ui->actionClearSort,
         .find = mDocks->ToggleFind(),
         .recordDetails = ui->actionToggleRecordDetails,
         .anchors = mDocks->ToggleAnchors(),
         .histogram = mDocks->ToggleHistogram(),
         .overviewRail = mDocks->ToggleOverviewRail(),
         .preferences = ui->actionPreferences},
        *mIcons,
        this
    );
    insertToolBar(mStreamControls->Toolbar(), mMainToolbar);
    connect(mMainToolbar, &MainToolbar::addFilterMenuOpening, mFilterController, &FilterController::FillAddMenu);
    connect(mMainToolbar, &MainToolbar::clearFiltersMenuOpening, mFilterController, &FilterController::FillRemoveMenu);
    connect(mMainToolbar, &MainToolbar::sortMenuOpening, mColumnMenus, &ColumnMenus::FillSortMenu);

    mIcons->Add(ui->menuRecentSessions->menuAction(), this, QStringLiteral(":/icons/file-clock.svg"));
    mIcons->FollowDocks();
    RefreshIcons();
}

void MainWindow::RefreshIcons()
{
    // Every tab has its own model, and switching tabs does not refresh the incoming one.
    for (const LogSession *session : hostedSessions())
    {
        session->Model()->RefreshHeaderIcons();
    }
    // The first palette change comes while the window is still being built.
    if (mIcons != nullptr)
    {
        mIcons->Refresh();
    }
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    if (event == nullptr)
    {
        return;
    }
    // Light/dark theme flip changes `WindowText` -> re-mint every
    // tinted icon. `StyleChange` covers the parallel style swap a
    // theme can apply via `qApp->setStyle`. `DevicePixelRatioChange`
    // covers a drag between monitors of different DPI -- the icon's
    // backing pixmap is allocated at the current DPR and must be
    // re-rasterised at the new one. `ThemeChange` covers OS-level
    // light/dark notifications (Windows in particular) that can
    // arrive without an accompanying palette diff. `OnThemeChanged`
    // covers the application-driven switch; this hook catches the
    // OS-level events that reach the window without going through
    // `ThemeControl`.
    const QEvent::Type type = event->type();
    if (type == QEvent::PaletteChange || type == QEvent::StyleChange || type == QEvent::ApplicationPaletteChange ||
        type == QEvent::ThemeChange || type == QEvent::DevicePixelRatioChange)
    {
        RefreshIcons();
    }
}

void MainWindow::ShowStateOfActiveSession()
{
    UpdateWindowTitle();
    SyncRotationHistoryActions();
}

#ifdef LOGAPP_BUILD_TESTING
void MainWindow::SetSessionModeForTest(TestSessionMode mode)
{
    switch (mode)
    {
    case TestSessionMode::Idle:
        mSession->SetMode(SessionMode::Idle);
        break;
    case TestSessionMode::Static:
        mSession->SetMode(SessionMode::Static);
        break;
    case TestSessionMode::LiveTail:
        mSession->SetMode(SessionMode::LiveTail);
        break;
    }
}

MainWindow::TestSessionMode MainWindow::SessionModeForTest() const noexcept
{
    switch (mSession->SessionMode())
    {
    case SessionMode::Idle:
        return TestSessionMode::Idle;
    case SessionMode::Static:
        return TestSessionMode::Static;
    case SessionMode::LiveTail:
        return TestSessionMode::LiveTail;
    }
    Q_UNREACHABLE_RETURN(TestSessionMode::Idle);
}

void MainWindow::SaveConfigurationToPathForTest(const QString &path, loglib::SaveScope scope)
{
    DoSaveConfiguration(path, scope);
}

void MainWindow::LoadConfigurationFromPathForTest(const QString &path)
{
    if (std::optional<loglib::LogConfiguration> configuration = ReadConfiguration(path); configuration.has_value())
    {
        mSession->Loader()->ReplaceWithFiles(std::move(*configuration), path, {});
    }
}

void MainWindow::LoadConfigurationOrSessionForTest(const QString &path)
{
    LoadConfigurationOrSession(path);
}

void MainWindow::SetCurrentSourceForTest(std::optional<loglib::SourceDescriptor> source)
{
    mSession->SetCurrentSource(std::move(source));
}

const std::optional<loglib::SourceDescriptor> &MainWindow::CurrentSourceForTest() const noexcept
{
    return mSession->CurrentSource();
}

void MainWindow::OpenFilesForTest(const QStringList &files, OpenMode mode)
{
    OpenLogs(files, mode);
}

MainWindow::MixedInputDispatch MainWindow::OpenMixedFilesForTest(const QStringList &files, OpenMode logMode)
{
    // Tests assert on the outcome enum directly. Code that needs
    // the applied config path can call `DispatchMixedOpenInput`.
    return DispatchMixedOpenInput(files, logMode).outcome;
}
#endif

bool MainWindow::AutoSaveSessionSnapshot(LogSession *session, bool publishOpenWindow)
{
#ifdef LOGAPP_BUILD_TESTING
    if (mFailNextAutoSaveForTest && session->CanPersistRestorableSnapshot())
    {
        mFailNextAutoSaveForTest = false;
        return false;
    }
#endif
    return session->SaveSnapshot(publishOpenWindow);
}

QStringList MainWindow::RestorableHostedSessionUuids() const
{
    QStringList result;
    for (const LogSession *session : hostedSessions())
    {
        if (session == nullptr)
        {
            continue;
        }
        const QString uuid = session->RestorableSessionUuid();
        if (!uuid.isEmpty())
        {
            result.append(uuid);
        }
    }
    return result;
}

/** It changes the sessions, although they are not part of the window object. */
// NOLINTNEXTLINE(readability-make-member-function-const)
void MainWindow::SaveSessionsForRestart()
{
    for (LogSession *session : hostedSessions())
    {
        (void)session->SaveForRestart();
    }
}

QString MainWindow::WorkspaceWindowUuid() const
{
    // Lazily allocate the identity on first read. `mutable`
    // avoids threading the pointer through a non-const getter.
    if (mWorkspaceWindowUuid.isEmpty())
    {
        mWorkspaceWindowUuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    return mWorkspaceWindowUuid;
}

logapp::persistence::WorkspaceWindow MainWindow::CaptureWorkspaceWindow() const
{
    logapp::persistence::WorkspaceWindow snapshot;
    snapshot.windowUuid = WorkspaceWindowUuid();
    snapshot.geometry = saveGeometry();
    snapshot.dockState = saveState();
    snapshot.activeTabIndex = (mTabWidget != nullptr) ? mTabWidget->currentIndex() : 0;
    for (const LogSession *session : hostedSessions())
    {
        logapp::persistence::WorkspaceTab tab;
        if (session != nullptr)
        {
            tab.sessionUuid = session->RestorableSessionUuid();
            tab.label = session->PresentationSnapshot().shortLabel;
            tab.customLabel = session->CustomTabLabel();
            tab.sourceMode = session->SourceMode();
        }
        snapshot.tabs.push_back(std::move(tab));
    }
    if (snapshot.activeTabIndex < 0 || std::cmp_greater_equal(snapshot.activeTabIndex, snapshot.tabs.size()))
    {
        // Empty tab strip and out-of-range indices both fall
        // back to the first tab; kept as a single assignment
        // so `bugprone-branch-clone` stays quiet.
        snapshot.activeTabIndex = 0;
    }
    return snapshot;
}

void MainWindow::ApplyWorkspaceWindow(const logapp::persistence::WorkspaceWindow &window, std::uint64_t generation)
{
    // Adopt the persisted uuid so future publishes overwrite
    // rather than duplicate. Empty stays empty; a first-time
    // capture allocates on demand via `WorkspaceWindowUuid()`.
    if (!window.windowUuid.isEmpty())
    {
        mWorkspaceWindowUuid = window.windowUuid;
    }

    if (mTabWidget == nullptr)
    {
        return;
    }

    QStringList restoreProblems;

    // The freshly-constructed window already has one Untitled
    // tab. Reuse it for the first restored tab if any exists
    // so the restore does not leave a leading blank.
    bool firstTabReused = false;
    for (std::size_t i = 0; i < window.tabs.size(); ++i)
    {
        const auto &tab = window.tabs[i];
        LogSession *targetSession = nullptr;
        if (!firstTabReused)
        {
            targetSession = SessionAtTab(0);
            firstTabReused = true;
        }
        else
        {
            const SessionInstanceId newId = AddNewTab(/*makeActive=*/false);
            (void)newId;
            targetSession = SessionAtTab(static_cast<int>(mTabs.size()) - 1);
        }
        if (targetSession == nullptr)
        {
            continue;
        }
        const auto applyPersistedNames = [&]() {
            if (targetSession == nullptr)
            {
                return;
            }
            if (!tab.customLabel.isEmpty())
            {
                targetSession->SetCustomTabLabel(tab.customLabel);
            }
            else if (!tab.label.isEmpty())
            {
                targetSession->SetFallbackTabLabel(tab.label);
            }
        };
        applyPersistedNames();
        if (tab.restorePolicy == logapp::persistence::RestorePolicy::Skip)
        {
            // Slot reserved; no restore work. The tab stays empty
            // and keeps its captured label when one was saved.
            continue;
        }
        // Reopen file-backed and live-tail sessions from the
        // generation snapshot, falling back to recents. Network
        // and stdin tabs stay empty. Missing or corrupt snapshots
        // leave this tab empty and do not abort later tabs.
        const bool canReopen = tab.sourceMode != SessionSourceMode::Empty &&
                               tab.sourceMode != SessionSourceMode::Network &&
                               tab.sourceMode != SessionSourceMode::Stdin;
        if (!canReopen || tab.sessionUuid.isEmpty())
        {
            continue;
        }
        QString jsonPath = logapp::persistence::WorkspacePersistence::SessionSnapshotPath(generation, tab.sessionUuid);
        if (jsonPath.isEmpty() || !QFileInfo::exists(jsonPath))
        {
            jsonPath = (mServices.history != nullptr) ? mServices.history->PathForUuid(tab.sessionUuid) : QString{};
        }
        if (jsonPath.isEmpty() || !QFileInfo::exists(jsonPath))
        {
            restoreProblems.append(
                tr("Tab %1: saved session %2 was not found.").arg(static_cast<int>(i) + 1).arg(tab.sessionUuid)
            );
            continue;
        }
        // The activate is safe: the caller's saved active-tab index is
        // applied after this loop so the visual current tab still
        // matches `window.activeTabIndex`.
        mTabWidget->setCurrentIndex(static_cast<int>(i));
        try
        {
            const QString problem =
                RestoreHostedTabFromJson(tab.sessionUuid, jsonPath, tab.sourceMode == SessionSourceMode::LiveTailFile);
            if (!problem.isEmpty())
            {
                restoreProblems.append(tr("Tab %1: %2").arg(static_cast<int>(i) + 1).arg(problem));
            }
        }
        catch (const std::exception &e)
        {
            restoreProblems.append(tr("Tab %1: %2").arg(static_cast<int>(i) + 1).arg(QString::fromUtf8(e.what())));
        }
        catch (...)
        {
            restoreProblems.append(tr("Tab %1: the saved session could not be reopened.").arg(static_cast<int>(i) + 1));
        }
        applyPersistedNames();
    }

    // Select the saved active tab AFTER every restore has
    // bound so the alias / dock swap only runs once per
    // launch on the tab the user actually wanted focused.
    const int tabCount = mTabWidget->count();
    if (tabCount > 0)
    {
        const int activeIdx = std::clamp(window.activeTabIndex, 0, tabCount - 1);
        mTabWidget->setCurrentIndex(activeIdx);
    }

    // Apply saved chrome LAST so it lands after every dock
    // has rebound. Restore while hidden: `restoreState` on a
    // visible QMainWindow can leave dangling dock-layout items
    // that crash on the next `setGeometry`. Empty blobs leave
    // chrome to `RestoreWindowChrome` so the saved layout is not applied
    // after a competing default `tabifyDockWidget`.
    if (!window.geometry.isEmpty() || !window.dockState.isEmpty())
    {
        try
        {
            ApplyWindowChrome(window.geometry, window.dockState);
        }
        catch (const std::exception &e)
        {
            restoreProblems.append(tr("Window layout: %1").arg(QString::fromUtf8(e.what())));
        }
        catch (...)
        {
            restoreProblems.append(tr("Window layout could not be restored."));
        }
    }

    if (!restoreProblems.isEmpty())
    {
        mServices.prompts.Show(
            this,
            UserPrompts::Severity::Warning,
            tr("Could Not Restore All Tabs"),
            tr("Some tabs from the previous session could not be reopened:\n\n%1")
                .arg(restoreProblems.join(QLatin1Char('\n')))
        );
    }
}

QString MainWindow::ClosePromptInformativeTextForTest(const LogSession &session)
{
    return ClosePromptInformativeText(session);
}

QString MainWindow::ClosePromptInformativeText(const LogSession &session)
{
    // A session that could be saved on its own can also be opened again, so there is nothing to explain.
    if (session.ShouldAutoSaveAfterStreaming(session.SessionMode()))
    {
        return {};
    }
    if (SavesColumnsOnly(session))
    {
        return QObject::tr(
            "Save writes the columns only. The filters, highlights and rows are lost, because standard input cannot be "
            "read again."
        );
    }
    return QObject::tr(
        "Save writes session settings such as columns, filters, and highlights. "
        "The source connection and retained rows are not included."
    );
}

bool MainWindow::PrepareSessionClose(LogSession *closing)
{
    if (closing == nullptr)
    {
        return true;
    }
    // Editor edits live in the shared widget until a tab switch
    // captures them. Close, New Session, and destructive open must
    // see that buffer before `CloseDecision()` runs.
    mHighlightRules->StoreEdits(closing);
    bool proceed = false;
    switch (closing->CloseDecision())
    {
    case SessionCloseDecision::Silent:
        proceed = true;
        break;
    case SessionCloseDecision::Autosave:
    {
        if (!AutoSaveSessionSnapshot(closing, /*publishOpenWindow=*/false))
        {
            mServices.prompts.Show(
                this,
                UserPrompts::Severity::Warning,
                tr("Could Not Save Session"),
                tr("The session could not be saved, so it was not closed. "
                   "Check that the sessions folder is writable and try again.")
            );
            proceed = false;
            break;
        }
        proceed = true;
        break;
    }
    case SessionCloseDecision::Prompt:
        proceed = PromptSaveDiscardCancel(closing);
        break;
    }
    if (proceed)
    {
        // Discarded or saved editor work must not remain on a reused session.
        closing->ClearHighlightEditorDraft();
    }
    return proceed;
}

bool MainWindow::PromptSaveDiscardCancel(LogSession *closing)
{
    const SessionPresentationSnapshot snapshot = closing->PresentationSnapshot();
    QString label = snapshot.sourceLabel;
    if (label.isEmpty())
    {
        label = snapshot.shortLabel;
    }
    if (label.isEmpty())
    {
        label = tr("this session");
    }

    const UserPrompts::Answer answer = mServices.prompts.Ask(
        this,
        {
            .severity = UserPrompts::Severity::Warning,
            .title = tr("Close Session"),
            .text = tr("%1 has unsaved changes.").arg(label),
            .explanation = ClosePromptInformativeText(*closing),
            .accept = tr("Save"),
            .discard = tr("Discard"),
        }
    );
    if (answer != UserPrompts::Answer::Accept)
    {
        return answer == UserPrompts::Answer::Discard;
    }

    const int previousIndex = (mTabWidget != nullptr) ? mTabWidget->currentIndex() : -1;
    const int closingIndex = TabIndexForSession(closing->InstanceId());
    if (mTabWidget != nullptr && closingIndex >= 0 && mTabWidget->currentIndex() != closingIndex)
    {
        mTabWidget->setCurrentIndex(closingIndex);
    }
    const bool saved = SaveSession();
    if (!saved && mTabWidget != nullptr && previousIndex >= 0 && mTabWidget->currentIndex() != previousIndex)
    {
        mTabWidget->setCurrentIndex(previousIndex);
    }
    return saved;
}

bool MainWindow::ActiveTabIsEmpty() const
{
    // Changed filters do not count, because opening a log into an empty tab is what the user made them for.
    return HasNothingLoaded(*mSession) && !mSession->Loader()->IsOpeningFile();
}

void MainWindow::EnsureFreshActiveTab(SessionInstanceId newTabId)
{
    if (!ActiveTabIsEmpty())
    {
        AddNewTab(/*makeActive=*/true, newTabId);
    }
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    // Run the base first so an `ignore()` from a subclass / event
    // filter aborts cleanly before we detach state.
    QMainWindow::closeEvent(event);
    if (!event->isAccepted())
    {
        return;
    }

    // Confirm every hosted session before any irreversible close work.
    // Autosave and prompts identify the session without requiring it
    // to be active. Restore the prior tab when the user cancels.
    const int previousActiveIndexForPrompt = (mTabWidget != nullptr) ? mTabWidget->currentIndex() : -1;
    bool cancelled = false;
    for (int idx = 0; std::cmp_less(idx, mTabs.size()); ++idx)
    {
        LogSession *session = SessionAtTab(idx);
        if (session == nullptr)
        {
            continue;
        }
        if (!PrepareSessionClose(session))
        {
            cancelled = true;
            break;
        }
    }
    if (cancelled)
    {
        if (mTabWidget != nullptr && previousActiveIndexForPrompt >= 0 &&
            previousActiveIndexForPrompt < mTabWidget->count() &&
            mTabWidget->currentIndex() != previousActiveIndexForPrompt)
        {
            mTabWidget->setCurrentIndex(previousActiveIndexForPrompt);
        }
        event->ignore();
        return;
    }

    // Persist geometry/dock layout before tear-down.
    SaveWindowChrome();

    // Ask all workers to stop at the same time, so that waiting for them below is short.
    for (const LogSession *session : hostedSessions())
    {
        session->Loader()->RequestStop();
        session->Exporter()->RequestStop();
    }

    // Save what the next start can restore. A followed file stays out of
    // Recent Sessions, and streams without a file are not saved at all.
    // Capture the workspace *before* detaching identity, because a
    // quit restores the tabs by their UUIDs.
    for (LogSession *session : hostedSessions())
    {
        if (session->IsFileTail() || session->ShouldAutoSaveAfterStreaming(session->EffectiveTerminalMode()))
        {
            (void)session->SaveForRestart();
        }
    }
    const logapp::persistence::WorkspaceWindow snapshot = CaptureWorkspaceWindow();
    for (LogSession *session : hostedSessions())
    {
        // This waits for the workers, so none of them can report to a window that is gone.
        session->Loader()->ResetForNewSource();
    }
    emit windowClosed(snapshot);
}

void MainWindow::SaveConfiguration()
{
    const QString file = mServices.prompts.ChooseFileToSave(
        this,
        {
            .title = tr("Save Configuration"),
            .folder = remembered::OpenFolder(),
            .filter = tr("JSON (*.json);;All Files (*)"),
        }
    );
    if (file.isEmpty())
    {
        return;
    }
    remembered::RememberOpenFolderOf(file);
    try
    {
        DoSaveConfiguration(file, loglib::SaveScope::Columns);
        statusBar()->showMessage(
            tr("Saved the columns to '%1'.").arg(QDir::toNativeSeparators(file)), STATUS_MESSAGE_TIMEOUT_MS
        );
    }
    catch (std::exception &e)
    {
        mServices.prompts.Show(this, UserPrompts::Severity::Warning, "Error Saving Configuration", e.what());
    }
}

bool MainWindow::SaveSession()
{
    // A stdin session's `<stdin>` locator cannot be reopened; a `Full` save would
    // serialise a stanza the load path can only reject with an info
    // popup. Offer to demote to `SaveScope::Columns` so the columns
    // round-trip cleanly and the on-disk config omits the useless
    // source field entirely.
    loglib::SaveScope effectiveScope = loglib::SaveScope::Full;
    if (SavesColumnsOnly(*mSession))
    {
        const UserPrompts::Answer answer = mServices.prompts.Ask(
            this,
            {
                .title = tr("Save Session (stdin)"),
                .text =
                    tr("This session was read from standard input, which cannot be reopened later. "
                       "The columns can still be saved so they apply to a future run."
                       "\n\nSave the columns only?"),
                .accept = tr("Save"),
                .acceptIsDefault = true,
            }
        );
        if (answer != UserPrompts::Answer::Accept)
        {
            return false;
        }
        effectiveScope = loglib::SaveScope::Columns;
    }

    const QString file = mServices.prompts.ChooseFileToSave(
        this,
        {
            .title = tr("Save Session"),
            .folder = remembered::OpenFolder(),
            .filter = tr("JSON (*.json);;All Files (*)"),
        }
    );
    if (file.isEmpty())
    {
        return false;
    }
    remembered::RememberOpenFolderOf(file);
    try
    {
        DoSaveConfiguration(file, effectiveScope);
        // Also after saving only the columns of a stdin session: the user was told that nothing else can be saved.
        mSession->ClearFiltersDirty();
        const QString message = effectiveScope == loglib::SaveScope::Full ? tr("Saved the session to '%1'.")
                                                                          : tr("Saved the columns to '%1'.");
        statusBar()->showMessage(message.arg(QDir::toNativeSeparators(file)), STATUS_MESSAGE_TIMEOUT_MS);
        return true;
    }
    catch (std::exception &e)
    {
        mServices.prompts.Show(this, UserPrompts::Severity::Warning, "Error Saving Session", e.what());
        return false;
    }
}

void MainWindow::DoSaveConfiguration(const QString &path, loglib::SaveScope scope)
{
    // Mirror unconditionally even though every mutation point already
    // keeps the configuration current -- documents intent and
    // protects against a mutator that forgets to mirror.
    // `scope` selects which subset lands on disk; `Save` throws on
    // I/O failure (callers catch).
    loglib::SaveConfiguration(mSession->BuildConfiguration(), logapp::QStringToFsPath(path), scope);
    // Save succeeded — runtime now matches disk, so drop `[*]`.
    // A throw above (correctly) skips this and leaves the marker set.
    // The session emits `filtersDirtyChanged(false)` which drives
    // the title refresh through the ctor-installed connection.
    // The marker stands for filters and highlight rules. A file with only
    // the columns does not hold them, so closing the tab still has to ask.
    if (scope == loglib::SaveScope::Full)
    {
        mSession->ClearFiltersDirty();
    }
}

void MainWindow::LoadConfiguration()
{
    const QString file = mServices.prompts.ChooseFileToOpen(
        this,
        {
            .title = tr("Load Configuration"),
            .folder = remembered::OpenFolder(),
            .filter = tr("JSON (*.json);;All Files (*)"),
        }
    );
    if (file.isEmpty())
    {
        return;
    }
    remembered::RememberOpenFolderOf(file);
    LoadConfigurationOrSession(file);
}

void MainWindow::LoadConfigurationOrSession(const QString &path)
{
    std::optional<loglib::LogConfiguration> parsed = ReadConfiguration(path);
    if (!parsed.has_value())
    {
        return;
    }
    if (const loglib::SourceDescriptor *files = FileSourceOf(parsed->source);
        files != nullptr && !ConfirmNetworkFiles(*files))
    {
        return;
    }
    // Ask before the reset, because there is nothing left to keep after it.
    if (!PrepareSessionClose(mSession))
    {
        return;
    }
    ReplaceTabWithSession(std::move(*parsed), path, /*uuid=*/{}, /*informIfNonFile=*/true);
}

std::optional<loglib::LogConfiguration> MainWindow::ReadConfiguration(const QString &path)
{
    try
    {
        return loglib::LoadConfiguration(logapp::QStringToFsPath(path));
    }
    catch (const std::exception &e)
    {
        mServices.prompts.Show(
            this, UserPrompts::Severity::Warning, tr("Error Parsing Configuration"), QString::fromUtf8(e.what())
        );
        return std::nullopt;
    }
}

const std::unordered_map<std::string, loglib::FilterCondition> &MainWindow::Filters() const
{
    return mSession->SimpleLeaves();
}

void MainWindow::OnThemeChanged()
{
    ApplyThemedWindowIcon();
    // The theme can change without a change of the palette, which is what changeEvent waits for.
    RefreshIcons();
}

void MainWindow::ApplyThemedWindowIcon()
{
    // Drive the icon off `ThemeKind` (not the OS palette) so the
    // icon matches the theme even in Force mode. No-theme test
    // path defaults to the light-OS icon.
    const loglib::ThemeKind kind =
        (mServices.theme != nullptr) ? mServices.theme->Active().kind : loglib::ThemeKind::Light;
    const QString iconPath =
        (kind == loglib::ThemeKind::Light) ? QStringLiteral(":/icon-black.png") : QStringLiteral(":/icon-white.png");
    // Set for the application, because a dialog that is already open does not follow the icon of its parent.
    QApplication::setWindowIcon(QIcon(iconPath));
}

void MainWindow::RebuildViewMenu()
{
    QMenu *viewMenu = ui->menuView;
    if (viewMenu == nullptr)
    {
        return;
    }
    viewMenu->clear();

    // Top entry so it stays reachable even when no columns exist.
    QAction *manageColumnsAction = viewMenu->addAction(tr("&Manage columns\u2026"));
    manageColumnsAction->setObjectName(QStringLiteral("actionManageColumns"));
    connect(manageColumnsAction, &QAction::triggered, mColumnMenus, &ColumnMenus::ShowManager);

    mDocks->AppendToggles(viewMenu);

    // Primary toolbar toggle. `QToolBar::toggleViewAction` returns a
    // cached checkable action whose state mirrors `QToolBar::isVisible()`
    // and which Qt keeps in sync without further wiring -- toggling
    // hides the toolbar and the user has a discoverable way to bring
    // it back. Metadata (objectName, text) was set once in
    // `BuildMainToolbar`; we only need to re-add the action to the
    // freshly cleared menu here. We deliberately don't expose
    // `mStreamToolbar`'s toggle: `UpdateStreamToolbarVisibility` is
    // the single source of truth for that bar (auto-shown when
    // streaming, idle otherwise) and a parallel menu toggle would
    // let the two states diverge.
    if (mMainToolbar != nullptr)
    {
        viewMenu->addAction(mMainToolbar->toggleViewAction());
    }

    viewMenu->addSeparator();
    mColumnMenus->AppendColumnToggles(viewMenu);
}
