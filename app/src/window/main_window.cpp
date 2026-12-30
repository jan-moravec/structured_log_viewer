#include "window/main_window.hpp"
#include "./ui_main_window.h"
#include "window/drop_areas.hpp"

#include "dialogs/preferences_editor.hpp"
#include "dialogs/regex_templates_editor.hpp"
#include "dialogs/shortcuts_dialog.hpp"
#include "docks/parse_errors_dock.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/log_session_presentation.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "settings/remembered_state.hpp"
#include "support/user_prompts.hpp"
#include "theme/theme_control.hpp"
#include "views/find_bar.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/start_page.hpp"
#include "window/action_hints.hpp"
#include "window/column_menus.hpp"
#include "window/disabled_reason.hpp"
#include "window/export_actions.hpp"
#include "window/filter_controller.hpp"
#include "window/find_controller.hpp"
#include "window/help_actions.hpp"
#include "window/highlight_rules_dialog.hpp"
#include "window/main_toolbar.hpp"
#include "window/menu_roles.hpp"
#include "window/pane_navigator.hpp"
#include "window/progress_presenter.hpp"
#include "window/recent_sessions_menu.hpp"
#include "window/rotation_actions.hpp"
#include "window/row_actions.hpp"
#include "window/session_archive.hpp"
#include "window/session_opener.hpp"
#include "window/session_tabs.hpp"
#include "window/status_panel.hpp"
#include "window/stream_controls.hpp"
#include "window/tab_menus.hpp"
#include "window/themed_icons.hpp"
#include "window/view_actions.hpp"
#include "window/window_docks.hpp"
#include "window/window_title.hpp"

#include <loglib/support/theme.hpp>

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QIcon>
#include <QKeySequence>
#include <QLatin1Char>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QStatusBar>
#include <QStringList>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>
#include <vector>

namespace
{

constexpr int STATUS_TIMEOUT_MS = static_cast<int>(StatusPanel::MESSAGE_TIMEOUT.count());

void ShowDialog(QWidget &dialog)
{
    dialog.show();
    dialog.raise();
    dialog.activateWindow();
}

/** Uses the icon that stands out from the theme. */
void ApplyApplicationIcon(const ThemeControl *theme)
{
    const bool isLight = theme == nullptr || theme->Active().kind == loglib::ThemeKind::Light;
    QApplication::setWindowIcon(
        QIcon(isLight ? QStringLiteral(":/icon-black.png") : QStringLiteral(":/icon-white.png"))
    );
}

} // namespace

MainWindow::MainWindow(WindowServices services, ChromeRestore chromeRestore, QWidget *parent)
    : QMainWindow(parent),
      mUi(std::make_unique<Ui::MainWindow>()),
      mServices(std::move(services)),
      mWorkspaceUuid(QUuid::createUuid().toString(QUuid::WithoutBraces))
{
    mUi->setupUi(this);
    ApplyApplicationIcon(mServices.theme);
    setAcceptDrops(true);

    CreateParts();
    ConnectParts();
    ConnectFileMenu();
    ConnectTabActions();
    ConnectOtherMenus();
    ConnectSettingsMenu();
    logapp::AddActionHints(*this);
    CreateToolbar();
    FillViewMenu();
    SetMenuRoles();

    // The saved positions can only be applied to docks and toolbars that exist.
    if (chromeRestore == ChromeRestore::FromSettings)
    {
        RestoreWindowChrome();
    }
    ConnectSession(activeSession(), activeSessionView());
    OnActiveTabChanged();
}

MainWindow::~MainWindow()
{
    // An open preferences dialog takes its preview back, which needs a complete window.
    delete mPreferencesEditor;

    // From here on, nothing that happens in a session or a dock may reach this window or its parts. The destructor of
    // QWidget hides the docks before it deletes them, and they announce that.
    BindParts(nullptr, nullptr);
    for (const LogSession *const session : mTabs->Sessions())
    {
        session->disconnect(this);
        session->Loader()->disconnect(this);
    }
    for (const QDockWidget *const dock : findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly))
    {
        dock->disconnect(this);
    }
    delete mTabs;
}

void MainWindow::CreateParts()
{
    mTabs = new SessionTabs(mServices, mUi->centralWidget);
    auto *const layout = new QVBoxLayout(mUi->centralWidget);
    layout->addWidget(mTabs, 1);

    mHighlightRules = new HighlightRulesDialog(mServices.prompts, mServices.theme, this);
    mArchive = new SessionArchive(mTabs, mHighlightRules, mServices, this);
    mOpener = new SessionOpener(mTabs, mArchive, mServices, this);
    mProgress = new ProgressPresenter(this);
    mIcons = new ThemedIcons(this);
    mStreamControls = new StreamControls(
        {.pause = mUi->actionPauseStream, .follow = mUi->actionFollowTail, .stop = mUi->actionStopStream},
        mServices.settings,
        *mIcons,
        this
    );
    mFilterController = new FilterController(mUi->menuFilters, mUi->actionClearAllFilters, mServices.theme, this);
    mColumnMenus = new ColumnMenus(mUi->menuSort, mUi->actionClearSort, mFilterController, mServices.theme, this);
    mDocks = new WindowDocks(
        mUi->actionToggleRecordDetails,
        mFilterController,
        mServices.settings,
        mServices.remembered,
        mServices.theme,
        this
    );
    mFindBar = new FindBar(mTabs);
    mTabs->SetHeader(mFindBar);
    mFindController = new FindController(mFindBar, this);
    mRowActions = new RowActions(mFilterController, mDocks->Anchors(), mServices.theme, this);
    mRotationActions = new RotationActions(
        mUi->actionAutoDetectRotationHistory, mUi->actionUndoRotationExpansion, mServices.settings, mArchive, this
    );
    mExportActions = new ExportActions(mServices.prompts, mServices.remembered, this);
    mStatusPanel = new StatusPanel(statusBar());
    mPreferencesEditor =
        new PreferencesEditor(mServices.settings, mServices.prompts, mServices.remembered, mServices.theme, this);
}

void MainWindow::ConnectParts()
{
    connect(mTabs, &SessionTabs::tabAdded, this, &MainWindow::ConnectSession);
    connect(mTabs, &SessionTabs::tabRemoving, this, [this](LogSession *session) {
        session->disconnect(this);
        session->Loader()->disconnect(this);
        mProgress->RemoveSession(session);
    });
    connect(mTabs, &SessionTabs::activeTabChanged, this, &MainWindow::OnActiveTabChanged);
    connect(mTabs, &SessionTabs::tabCloseRequested, this, &MainWindow::CloseTab);

    const auto *const tabMenus = new TabMenus(mTabs, {mUi->actionNewTab});
    connect(tabMenus, &TabMenus::clearRequested, this, &MainWindow::ClearTab);
    connect(tabMenus, &TabMenus::closeRequested, this, &MainWindow::CloseTabs);
    connect(tabMenus, &TabMenus::statusMessage, this, [this](const QString &message) {
        ShowStatus(activeSession(), message);
    });

    connect(mFilterController, &FilterController::statusMessage, this, [this](const QString &message) {
        ShowStatus(activeSession(), message);
    });
    connect(mColumnMenus, &ColumnMenus::columnEdited, mStatusPanel, &StatusPanel::RefreshMismatchedColumns);
    connect(mStreamControls, &StreamControls::ticked, mStatusPanel, &StatusPanel::RefreshSource);
    connect(mStreamControls, &StreamControls::ticked, this, &MainWindow::UpdateTitle);

    connect(mStatusPanel, &StatusPanel::clearFiltersClicked, mUi->actionClearAllFilters, &QAction::trigger);
    connect(mStatusPanel, &StatusPanel::clearSortClicked, mUi->actionClearSort, &QAction::trigger);
    connect(mStatusPanel, &StatusPanel::mismatchedColumnsClicked, mColumnMenus, &ColumnMenus::ShowDiagnostics);
    connect(mStatusPanel, &StatusPanel::undoRemovalClicked, mRowActions, &RowActions::UndoRemoval);
    connect(mStatusPanel, &StatusPanel::parseErrorsClicked, mDocks, &WindowDocks::RevealParseErrors);
    connect(mDocks->ParseErrors(), &ParseErrorsDock::countChanged, mStatusPanel, &StatusPanel::ShowParseErrorCount);

    if (mServices.theme != nullptr)
    {
        connect(mServices.theme, &ThemeControl::themeChanged, this, [this] {
            ApplyApplicationIcon(mServices.theme);
            mIcons->Refresh();
        });
    }
}

void MainWindow::ConnectFileMenu()
{
    connect(mUi->actionNewWindow, &QAction::triggered, this, &MainWindow::newWindowRequested);
    // Without a history, windows would not be restored together.
    if (mServices.history == nullptr)
    {
        logapp::SetDisabledReason(mUi->actionNewWindow, tr("The recent sessions are not available."));
    }
    connect(mUi->actionNewSession, &QAction::triggered, this, [this] { ClearTab(activeSession()); });

    connect(mUi->actionOpen, &QAction::triggered, mOpener, &SessionOpener::ChooseFiles);
    connect(mUi->actionAddToThisTab, &QAction::triggered, mOpener, &SessionOpener::ChooseFilesToAdd);
    mDropAreas = new DropAreas(this);
    connect(mDropAreas, &DropAreas::dropped, this, [this](const QStringList &files, SessionOpener::Mode mode) {
        mOpener->Open(files, mode);
    });
    connect(mUi->actionOpenLogStream, &QAction::triggered, mOpener, &SessionOpener::ChooseFileToFollow);
    connect(mUi->actionOpenNetworkStream, &QAction::triggered, mOpener, &SessionOpener::ChooseNetworkStream);
    connect(mUi->actionChangeAddress, &QAction::triggered, mOpener, &SessionOpener::ChangeAddress);
    connect(mUi->actionLoadConfiguration, &QAction::triggered, mOpener, &SessionOpener::ChooseConfiguration);

    const auto *const recentSessions = new RecentSessionsMenu(mUi->menuRecentSessions, mServices.history);
    connect(recentSessions, &RecentSessionsMenu::sessionChosen, mOpener, &SessionOpener::OpenRecent);
    connect(recentSessions, &RecentSessionsMenu::cleared, this, [this] { activeSession()->DetachAutoSaveUuid(); });

    connect(mUi->actionSaveConfiguration, &QAction::triggered, this, [this] {
        mArchive->SaveColumns(activeSession());
    });
    connect(mUi->actionSaveSession, &QAction::triggered, this, [this] { mArchive->SaveSession(activeSession()); });
    mUi->actionSaveSession->setShortcuts(
        {QKeySequence(QStringLiteral("Ctrl+S")), QKeySequence(QStringLiteral("Ctrl+Shift+S"))}
    );
    connect(mUi->actionExportFilteredRows, &QAction::triggered, mExportActions, &ExportActions::ExportRows);
    connect(mUi->actionExportSessionBundle, &QAction::triggered, mExportActions, &ExportActions::ExportBundle);
    connect(mUi->actionExit, &QAction::triggered, this, [] { QApplication::closeAllWindows(); });
}

void MainWindow::ConnectTabActions()
{
    mUi->actionNewTab->setShortcuts({QKeySequence(QStringLiteral("Ctrl+T")), QKeySequence(QStringLiteral("Ctrl+N"))});
    connect(mUi->actionNewTab, &QAction::triggered, this, [this] { mTabs->AddTab(); });
    connect(mUi->actionRenameTab, &QAction::triggered, this, [this] { mTabs->StartRename(mTabs->currentIndex()); });
    connect(mUi->actionCloseTab, &QAction::triggered, this, [this] { CloseTab(mTabs->currentIndex()); });

    // The form can only hold one shortcut for an action. The first one is what the list of shortcuts shows.
    mUi->actionNextTab->setShortcuts(
        {QKeySequence(QStringLiteral("Ctrl+Tab")), QKeySequence(QStringLiteral("Ctrl+PgDown"))}
    );
    connect(mUi->actionNextTab, &QAction::triggered, this, [this] { mTabs->SelectNeighbor(1); });
    mUi->actionPreviousTab->setShortcuts(
        {QKeySequence(QStringLiteral("Ctrl+Shift+Tab")), QKeySequence(QStringLiteral("Ctrl+PgUp"))}
    );
    connect(mUi->actionPreviousTab, &QAction::triggered, this, [this] { mTabs->SelectNeighbor(-1); });
}

void MainWindow::ConnectOtherMenus()
{
    connect(mUi->actionCopy, &QAction::triggered, this, [this] {
        activeSessionView()->TableView()->CopySelectedRowsToClipboard();
    });
    mUi->actionFind->setToolTip(tr("Find in logs. Press again to close."));
    connect(mUi->actionCopyCell, &QAction::triggered, this, [this] { activeSessionView()->CopyCurrentCell(); });
    connect(mUi->actionSelectAll, &QAction::triggered, this, &MainWindow::SelectAll);
    mRowActions->FillAnchorsMenu(mUi->menuAnchors);
    mUi->menuEdit->insertAction(mUi->actionCopy, mRowActions->UndoRemovalAction());
    mUi->menuEdit->insertSeparator(mUi->actionCopy);
    mRowActions->PutFirstInRowMenu({mUi->actionCopy, mUi->actionCopyCell});
    connect(mRowActions, &RowActions::detailsRequested, mDocks, &WindowDocks::ShowRecordDetails);
    connect(mUi->actionFind, &QAction::triggered, mFindController, &FindController::Toggle);
    connect(mUi->actionFindNext, &QAction::triggered, mFindController, [this] { mFindController->Repeat(true); });
    connect(mUi->actionFindPrevious, &QAction::triggered, mFindController, [this] { mFindController->Repeat(false); });
    connect(mUi->actionGotoLine, &QAction::triggered, this, [this] { activeSessionView()->PromptGotoLine(); });
    connect(mUi->actionGotoTimestamp, &QAction::triggered, this, [this] {
        activeSessionView()->PromptGotoTimestamp();
    });

    new ViewActions(
        {
            .zoomIn = mUi->actionZoomIn,
            .zoomOut = mUi->actionZoomOut,
            .resetZoom = mUi->actionResetZoom,
            .compactRows = mUi->actionCompactRows,
            .fullScreen = mUi->actionFullScreen,
        },
        mServices.settings,
        this
    );
    connect(mUi->actionManageColumns, &QAction::triggered, mColumnMenus, &ColumnMenus::ShowManager);
    mFilterController->ListFiltersBefore(mUi->menuFilters->insertSeparator(mUi->actionHighlightRules));

    connect(mUi->actionAddFilter, &QAction::triggered, mFilterController, [this] { mFilterController->AddFilter(); });
    connect(mUi->actionAdvancedFilter, &QAction::triggered, mFilterController, &FilterController::OpenAdvancedEditor);

    // Depending on the keyboard, the slash needs Shift, and then the keys give a question mark.
    mUi->actionShowShortcuts->setShortcuts(
        {QKeySequence(QStringLiteral("Ctrl+/")), QKeySequence(QStringLiteral("Ctrl+?"))}
    );
    connect(mUi->actionShowShortcuts, &QAction::triggered, this, &MainWindow::ShowShortcuts);
    const auto *const help = new HelpActions(
        {
            .documentation = mUi->actionDocumentation,
            .reportProblem = mUi->actionReportProblem,
            .about = mUi->actionAbout,
        },
        this
    );
    connect(help, &HelpActions::statusMessage, this, [this](const QString &message) {
        ShowStatus(activeSession(), message);
    });
}

void MainWindow::ConnectSettingsMenu()
{
    connect(mUi->actionPreferences, &QAction::triggered, this, [this] {
        mPreferencesEditor->UpdateFields();
        ShowDialog(*mPreferencesEditor);
    });
    connect(mUi->actionHighlightRules, &QAction::triggered, mHighlightRules, &HighlightRulesDialog::Open);
    connect(mUi->actionRegexTemplates, &QAction::triggered, this, &MainWindow::ShowRegexTemplates);
    if (mServices.templates == nullptr)
    {
        logapp::SetDisabledReason(mUi->actionRegexTemplates, tr("Your own regex templates are not available."));
    }
}

void MainWindow::CreateToolbar()
{
    auto *const toolbar = new MainToolbar(
        {
            .open = mUi->actionOpen,
            .openLogStream = mUi->actionOpenLogStream,
            .openNetworkStream = mUi->actionOpenNetworkStream,
            .addFilter = mUi->actionAddFilter,
            .clearFilters = mUi->actionClearAllFilters,
            .sortBy = mUi->actionSortBy,
            .clearSort = mUi->actionClearSort,
            .find = mFindController->ToggleAction(),
            .recordDetails = mUi->actionToggleRecordDetails,
            .anchors = mDocks->ToggleAnchors(),
            .histogram = mDocks->ToggleHistogram(),
            .overviewRail = mDocks->ToggleOverviewRail(),
            .preferences = mUi->actionPreferences,
        },
        *mIcons,
        this
    );
    insertToolBar(mStreamControls->Toolbar(), toolbar);
    mToggleToolbar = toolbar->toggleViewAction();
    connect(toolbar, &MainToolbar::addFilterMenuOpening, mFilterController, &FilterController::FillAddMenu);
    connect(toolbar, &MainToolbar::clearFiltersMenuOpening, mFilterController, &FilterController::FillRemoveMenu);
    connect(toolbar, &MainToolbar::sortMenuOpening, mColumnMenus, &ColumnMenus::FillSortMenu);

    mPaneNavigator = new PaneNavigator(
        mTabs, mFindBar, {.panels = mDocks->Panels(), .toolbars = {toolbar, mStreamControls->Toolbar()}}, this
    );

    mIcons->Add(mUi->menuRecentSessions->menuAction(), this, QStringLiteral(":/icons/file-clock.svg"));
    mIcons->FollowDocks();
    mIcons->Refresh();
}

void MainWindow::ConnectSession(LogSession *session, LogSessionView *view)
{
    connect(session, &LogSession::presentationChanged, this, [this, session] {
        UpdateTitle();
        if (session == activeSession())
        {
            UpdateActions();
        }
    });
    connect(view, &LogSessionView::hideOverviewRailRequested, mDocks, [this] {
        mDocks->ToggleOverviewRail()->setChecked(false);
    });
    connect(session, &LogSession::firstLiveRowsArrived, this, &MainWindow::UpdateTitle);
    connect(session, &LogSession::configurationApplied, this, &MainWindow::UpdateTitle);
    // Its columns are something to save.
    connect(session, &LogSession::configurationApplied, this, [this, session] {
        if (session == activeSession())
        {
            UpdateActions();
        }
    });
    connect(session->Loader(), &SessionLoader::loadingFinished, this, &MainWindow::UpdateTitle);

    connect(session, &LogSession::statusMessage, this, [this, session](const QString &message) {
        ShowStatus(session, message);
    });
    connect(session, &LogSession::failed, this, [this, session](const QString &title, const QString &message) {
        ShowFailure(session, title, message);
    });
    connect(
        session,
        &LogSession::errorsReported,
        this,
        [this, session](const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source) {
            mDocks->ShowParseErrors(session, title, errors, source);
        }
    );
    connect(session->Loader(), &SessionLoader::sourceReset, this, [this, session] {
        mDocks->ForgetParseErrors(session);
    });

    connect(view, &LogSessionView::statusMessageRequested, this, [this, session](const QString &message) {
        ShowStatus(session, message);
    });
    connect(view, &LogSessionView::clearFiltersRequested, mUi->actionClearAllFilters, &QAction::trigger);
    connect(view, &LogSessionView::advancedFilterRequested, mUi->actionAdvancedFilter, &QAction::trigger);
    connect(view, &LogSessionView::startListeningRequested, this, [session] { session->Loader()->StartListening(); });
    connect(view, &LogSessionView::changeAddressRequested, mOpener, &SessionOpener::ChangeAddress);
    connect(view, &LogSessionView::changeFailedAddressRequested, mOpener, &SessionOpener::ChangeFailedAddress);
    connect(view, &LogSessionView::openAnotherFileRequested, mUi->actionOpen, &QAction::trigger);
    connect(view, &LogSessionView::separateTabsRequested, mOpener, [this, session] {
        mOpener->OpenInSeparateTabs(session);
    });
    connect(view, &LogSessionView::regexTemplatesRequested, mUi->actionRegexTemplates, &QAction::trigger);
    connect(view, &LogSessionView::rowNotVisible, this, [this, session] {
        ShowStatus(session, tr("Row is not currently visible."));
    });
    mProgress->AddSession(session, view);
    view->SetStartPage(CreateStartPage());
}

StartPage *MainWindow::CreateStartPage()
{
    auto *const page = new StartPage({
        .open = {mUi->actionOpen, mUi->actionOpenLogStream, mUi->actionOpenNetworkStream},
        .shortcuts =
            {
                mUi->actionOpen,
                mUi->actionFind,
                mUi->actionAddFilter,
                mUi->actionNewTab,
                mDocks->ToggleAnchors(),
                mUi->actionShowShortcuts,
            },
        .recentSessions = mUi->menuRecentSessions,
        .history = mServices.history,
    });
    connect(page, &StartPage::sessionChosen, mOpener, &SessionOpener::OpenRecent);
    return page;
}

LogSession *MainWindow::activeSession() const
{
    return mTabs->ActiveSession();
}

LogSessionView *MainWindow::activeSessionView() const
{
    return mTabs->ActiveView();
}

void MainWindow::ClearTab(LogSession *session)
{
    if (mArchive->PrepareClose(session))
    {
        session->Clear();
    }
}

void MainWindow::CloseTabs(const QList<LogSession *> &sessions)
{
    for (const LogSession *const session : sessions)
    {
        // A tab can be gone since the menu opened.
        const int index = mTabs->IndexOf(session);
        if (index >= 0 && !CloseTab(index))
        {
            return;
        }
    }
}

bool MainWindow::CloseTab(int index)
{
    mTabs->CancelRename();
    LogSession *const session = mTabs->SessionAt(index);
    if (session == nullptr || !mArchive->PrepareClose(session))
    {
        return false;
    }
    if (mTabs->count() < 2)
    {
        session->Clear();
        return true;
    }
    mTabs->RemoveTab(mTabs->IndexOf(session));
    UpdateTitle();
    return true;
}

void MainWindow::OnActiveTabChanged()
{
    BindParts(activeSession(), activeSessionView());
    UpdateTitle();
    UpdateActions();
    // Last, because it can open a dialog.
    ShowPendingMessages();
}

void MainWindow::BindParts(LogSession *session, LogSessionView *view)
{
    mStatusPanel->Bind(session);
    mStreamControls->Bind(session, view);
    mFindController->Bind(session, view);
    mFilterController->Bind(session);
    mColumnMenus->Bind(session, view);
    mDocks->Bind(session, view);
    mRowActions->Bind(session, view);
    mRotationActions->Bind(session);
    mExportActions->Bind(session, view);
    mHighlightRules->Bind(session);
    mProgress->SetActiveSession(session);
}

void MainWindow::ShowPendingMessages()
{
    const SessionPendingPresentation pending = activeSession()->TakePendingPresentation();
    if (!pending.statusMessage.isEmpty())
    {
        statusBar()->showMessage(pending.statusMessage, pending.statusTimeoutMs);
    }
    if (pending.raiseParseErrors)
    {
        mDocks->OfferParseErrors();
    }
    if (!pending.failureMessage.isEmpty())
    {
        mServices.prompts.Show(this, UserPrompts::Severity::Warning, pending.failureTitle, pending.failureMessage);
    }
}

void MainWindow::ShowStatus(LogSession *session, const QString &message)
{
    if (session == activeSession())
    {
        statusBar()->showMessage(message, STATUS_TIMEOUT_MS);
    }
    else
    {
        session->QueueStatusMessage(message, STATUS_TIMEOUT_MS);
    }
}

void MainWindow::ShowFailure(LogSession *session, const QString &title, const QString &message)
{
    if (session == activeSession())
    {
        mServices.prompts.Show(this, UserPrompts::Severity::Warning, title, message);
    }
    else
    {
        session->QueueFailureNotice(title, message);
    }
}

void MainWindow::UpdateTitle()
{
    logapp::ShowWindowTitle(*this, *activeSession());
    setWindowModified(std::ranges::any_of(mTabs->Sessions(), &LogSession::HasUnsavedChanges));
}

void MainWindow::UpdateActions()
{
    // The parser works with a copy of the columns, so they are neither replaced nor saved before it ends.
    QString reason;
    if (activeSession()->IsSessionActive())
    {
        reason = activeSession()->IsLiveTailSession() ? tr("Stop the stream first.")
                                                      : tr("Wait until the log has been read.");
    }
    for (QAction *const action : {mUi->actionLoadConfiguration, mUi->actionSaveConfiguration})
    {
        logapp::SetDisabledReason(action, reason);
    }
    // A tab without a log can still have a loaded configuration with changed filters.
    QString saveReason = reason;
    if (saveReason.isEmpty() && !activeSession()->CurrentSource().has_value() &&
        activeSession()->Model()->columnCount() == 0 && !activeSession()->HasUnsavedChanges())
    {
        saveReason = tr("There is nothing to save.");
    }
    logapp::SetDisabledReason(mUi->actionSaveSession, saveReason);
    const QString noLog = activeSession()->HasNoLog() ? tr("This tab has no log.") : QString();
    for (QAction *const action :
         {mUi->actionCopy, mUi->actionCopyCell, mUi->actionSelectAll, mUi->actionFindNext, mUi->actionFindPrevious})
    {
        logapp::SetDisabledReason(action, noLog);
    }
    QString addReason;
    if (!SessionOpener::TakesMoreFiles(*activeSession()))
    {
        addReason = tr("A stream cannot take more files.");
    }
    else if (activeSession()->HasNoLog() && !activeSession()->Loader()->IsOpeningFile())
    {
        addReason = tr("This tab has no log to add to. Use Open instead.");
    }
    logapp::SetDisabledReason(mUi->actionAddToThisTab, addReason);
    logapp::SetDisabledReason(
        mUi->actionChangeAddress,
        activeSession()->IsNetworkStream() ? QString() : tr("This tab does not listen on an address.")
    );
}

void MainWindow::FillViewMenu()
{
    QMenu *const menu = mUi->menuView;
    mDocks->AppendToggles(menu);
    menu->addSeparator();
    menu->addActions({mToggleToolbar, mStreamControls->ToolbarToggle()});
    menu->addSeparator();
    menu->addAction(mUi->actionManageColumns);
    menu->addAction(mUi->actionCompactRows);
    menu->addSeparator();
    menu->addActions({mUi->actionZoomIn, mUi->actionZoomOut, mUi->actionResetZoom});
    menu->addSeparator();
    menu->addAction(mUi->actionFullScreen);
    menu->addSeparator();
    menu->addActions({mUi->actionNextTab, mUi->actionPreviousTab});
    menu->addSeparator();
    mPaneNavigator->AppendActions(menu);
    // A menu draws an icon in place of the check mark, so entries that can be on or off show none there.
    for (QAction *const action : menu->actions())
    {
        if (action->isCheckable())
        {
            action->setIconVisibleInMenu(false);
        }
    }
}

void MainWindow::SetMenuRoles()
{
    mUi->actionExit->setMenuRole(QAction::QuitRole);
    mUi->actionAbout->setMenuRole(QAction::AboutRole);
    mUi->actionPreferences->setMenuRole(QAction::PreferencesRole);
    auto *const roles = new MenuRoles(this);
    roles->Watch(mUi->menuBar);
}

void MainWindow::SelectAll() const
{
    // A list in a panel can have the focus, and then the user means its entries.
    auto *const list = qobject_cast<QAbstractItemView *>(QApplication::focusWidget());
    QAbstractItemView *const view = list != nullptr ? list : activeSessionView()->TableView();
    view->selectAll();
}

void MainWindow::ShowRegexTemplates()
{
    if (mRegexTemplatesEditor == nullptr)
    {
        mRegexTemplatesEditor = new RegexTemplatesEditor(mServices.templates, mServices.prompts, this);
        if (const ThemeControl *const theme = mServices.theme; theme != nullptr)
        {
            const auto setLogFont = [this, theme] { mRegexTemplatesEditor->SetLogFont(theme->LogFont()); };
            setLogFont();
            connect(theme, &ThemeControl::logFontChanged, mRegexTemplatesEditor, setLogFont);
        }
    }
    else
    {
        mRegexTemplatesEditor->RefreshList();
    }
    ShowDialog(*mRegexTemplatesEditor);
}

void MainWindow::ShowShortcuts()
{
    if (mShortcutsDialog == nullptr)
    {
        mShortcutsDialog = new ShortcutsDialog(this, this);
    }
    ShowDialog(*mShortcutsDialog);
}

void MainWindow::RestoreWindowChrome()
{
    const auto [geometry, dockState] = mServices.remembered.LoadWindowChrome();
    ApplyWindowChrome(geometry, dockState);
}

void MainWindow::ApplyWindowChrome(const QByteArray &geometry, const QByteArray &dockState)
{
    // Hide a visible window meanwhile, so that it does not jump on the screen.
    const bool wasVisible = isVisible();
    setUpdatesEnabled(false);
    if (wasVisible)
    {
        hide();
    }
    if (!geometry.isEmpty())
    {
        restoreGeometry(geometry);
    }
    if (!dockState.isEmpty() && restoreState(dockState))
    {
        mDocks->KeepRestoredWidths();
    }
    else
    {
        mDocks->ArrangeByDefault();
    }
    // The saved state can show the stream toolbar, which depends on the tab and on a choice of the user.
    mStreamControls->Refresh();
    if (wasVisible)
    {
        show();
    }
    setUpdatesEnabled(true);
}

logapp::persistence::WorkspaceWindow MainWindow::CaptureWorkspaceWindow() const
{
    return {
        .windowUuid = mWorkspaceUuid,
        .geometry = saveGeometry(),
        .dockState = saveState(),
        .tabs = mArchive->CaptureTabs(),
        .activeTabIndex = mTabs->currentIndex(),
    };
}

void MainWindow::ApplyWorkspaceWindow(const logapp::persistence::WorkspaceWindow &window, const QString &snapshotFolder)
{
    if (!window.windowUuid.isEmpty())
    {
        mWorkspaceUuid = window.windowUuid;
    }
    const QStringList problems = mArchive->RestoreTabs(window.tabs, snapshotFolder);
    mTabs->setCurrentIndex(std::clamp(window.activeTabIndex, 0, mTabs->count() - 1));
    if (!window.geometry.isEmpty() || !window.dockState.isEmpty())
    {
        ApplyWindowChrome(window.geometry, window.dockState);
    }
    if (!problems.isEmpty())
    {
        mServices.prompts.Show(
            this,
            UserPrompts::Severity::Warning,
            tr("Could Not Restore All Tabs"),
            tr("Some tabs from the previous session could not be reopened:\n\n%1").arg(problems.join(QLatin1Char('\n')))
        );
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (SessionOpener::AcceptsDrop(*event->mimeData()))
    {
        event->acceptProposedAction();
        OfferDropAreas(*event);
    }
}

void MainWindow::dragMoveEvent(QDragMoveEvent *event)
{
    if (SessionOpener::AcceptsDrop(*event->mimeData()))
    {
        event->acceptProposedAction();
        OfferDropAreas(*event);
    }
}

void MainWindow::OfferDropAreas(const QDragMoveEvent &event)
{
    // The areas are below the menu bar. Over the bar itself they would never get the leave event that hides them.
    const int top = menuBar()->isNativeMenuBar() ? 0 : menuBar()->geometry().bottom() + 1;
    const QRect place = rect().adjusted(0, top, 0, 0);
    if (mDropAreas->isHidden() && place.contains(event.position().toPoint()))
    {
        mDropAreas->Offer(SessionOpener::DroppedFiles(*event.mimeData()), *activeSession(), place);
    }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    if (event->mimeData()->hasUrls())
    {
        mDropAreas->hide();
        mOpener->OpenDropped(*event->mimeData());
        event->acceptProposedAction();
    }
}

bool MainWindow::event(QEvent *event)
{
    const QEvent::Type type = event->type();
    // The theme changes the palette itself, which must not look like a change of the system.
    if ((type == QEvent::ApplicationPaletteChange || type == QEvent::ThemeChange) && mServices.theme != nullptr &&
        !mServices.theme->IsApplyingTheme())
    {
        mServices.theme->Reevaluate();
    }
    if (type == QEvent::ApplicationFontChange && mServices.theme != nullptr)
    {
        mServices.theme->FollowApplicationFont();
    }
    return QMainWindow::event(event);
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    switch (event->type())
    {
    case QEvent::PaletteChange:
    case QEvent::StyleChange:
    case QEvent::ApplicationPaletteChange:
    case QEvent::ThemeChange:
    case QEvent::DevicePixelRatioChange:
        // These can arrive before the constructor has created the parts.
        if (mIcons != nullptr)
        {
            mIcons->Refresh();
        }
        break;
    default:
        break;
    }
}

QMenu *MainWindow::createPopupMenu()
{
    // The same entries as in View and in the same order. Qt would list the panels in the order they were made.
    auto *const menu = new QMenu(this);
    menu->setToolTipsVisible(true);
    mDocks->AppendToggles(menu);
    menu->addSeparator();
    menu->addActions({mToggleToolbar, mStreamControls->ToolbarToggle()});
    return menu;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    // An event filter can refuse to close the window.
    QMainWindow::closeEvent(event);
    if (!event->isAccepted())
    {
        return;
    }
    if (!mArchive->PrepareCloseAll())
    {
        event->ignore();
        return;
    }
    mServices.remembered.SaveWindowChrome({.geometry = saveGeometry(), .dockState = saveState()});

    // Tell all of them first, so that they stop at the same time.
    const std::vector<LogSession *> sessions = mTabs->Sessions();
    for (const LogSession *const session : sessions)
    {
        session->Loader()->RequestStop();
        session->Exporter()->RequestStop();
    }
    // Take the snapshot while the sessions still have their identities, by which they are found again.
    mArchive->SaveOnClose();
    const logapp::persistence::WorkspaceWindow snapshot = CaptureWorkspaceWindow();
    for (const LogSession *const session : sessions)
    {
        // This waits for the workers.
        session->Loader()->ResetForNewSource();
    }
    emit windowClosed(snapshot);
}
