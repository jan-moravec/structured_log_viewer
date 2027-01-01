/**
 * @brief The main window of the program.
 *
 * MainWindow creates the parts of a window and connects them with each other and with the menus. The work is done by
 * the parts: SessionTabs has the sessions, SessionOpener opens logs, SessionArchive saves sessions, and the other
 * classes of this folder each look after one menu, toolbar or group of docks. When another tab is selected, the window
 * passes its session to each part with a function called Bind.
 *
 * Application creates the windows, and WindowServices has what they share.
 */
#pragma once

#include "session/saved_window.hpp"
#include "session/session_store.hpp"
#include "tabs/window_services.hpp"
#include "views/tab_commands.hpp"

#include <QByteArray>
#include <QList>
#include <QMainWindow>
#include <QString>

#include <cstdint>
#include <memory>
#include <vector>

QT_BEGIN_NAMESPACE
namespace Ui
{
class MainWindow;
}
QT_END_NAMESPACE
class QDragMoveEvent;

namespace logapp
{

class ColumnMenus;
class ExportActions;
class FilterController;
class FindBar;
class FindController;
class HighlightRulesController;
class LogSession;
class LogSessionView;
class PaneNavigator;
class PreferencesEditor;
class ProgressPresenter;
class RegexTemplatesEditor;
class RotationActions;
class RowActions;
class SessionArchive;
class DropAreas;
class SessionOpener;
class SessionTabs;
class ShortcutsDialog;
class StartPage;
class StatusPanel;
class StreamControls;
class ThemedIcons;
class WindowDocks;

/** @brief One window with its tabs. */
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    /** @brief Whether the window takes its size and docks from the last window right away. */
    enum class ChromeRestore : std::uint8_t
    {
        FromSettings,
        /** @brief The caller does that later, with RestoreWindow or RestoreWindowChrome. */
        Deferred,
    };

    explicit MainWindow(
        WindowServices services, ChromeRestore chromeRestore = ChromeRestore::FromSettings, QWidget *parent = nullptr
    );
    ~MainWindow() override;

    MainWindow(const MainWindow &) = delete;
    MainWindow &operator=(const MainWindow &) = delete;
    MainWindow(MainWindow &&) = delete;
    MainWindow &operator=(MainWindow &&) = delete;

    [[nodiscard]] SessionTabs *Tabs() const noexcept
    {
        return mTabs;
    }

    [[nodiscard]] SessionOpener *Opener() const noexcept
    {
        return mOpener;
    }

    [[nodiscard]] SessionArchive *Archive() const noexcept
    {
        return mArchive;
    }

    /** @brief The session of the selected tab. */
    [[nodiscard]] LogSession *ActiveSession() const;
    [[nodiscard]] LogSessionView *ActiveView() const;

    /** @brief Applies the size and the docks of the window that was closed last. */
    void RestoreWindowChrome();

    /** @brief Describes this window and its tabs for the next start. */
    [[nodiscard]] SavedWindow CaptureWindow() const;

    /**
     * @brief Brings a saved window back.
     *
     * @return One text for each tab that could not be opened, for ShowRestoreProblems.
     */
    [[nodiscard]] QStringList RestoreWindow(const SavedWindow &window);

    /** @brief Tells the user which tabs could not be opened. Does nothing without any. */
    void ShowRestoreProblems(const QStringList &problems);

    /**
     * @brief Gives away the handles of the tabs that closing the window ended, so that their sessions stay saved while
     * the program still has to save this window.
     */
    [[nodiscard]] std::vector<SavedSession> TakeClosedSessions() noexcept
    {
        return std::move(mClosedSessions);
    }

    /** @brief Creates the menu for a right click on a toolbar or on the title of a panel. */
    QMenu *createPopupMenu() override;

    /** @brief Notices changes of the panels and toolbars, which are saved with the window. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /** @brief Announces that the user closed the window. The snapshot was taken before the sessions ended. */
    void windowClosed(const SavedWindow &snapshot);

    /** @brief Something that the program saves about this window or its sessions changed. */
    void savedStateChanged();

    /** @brief The user asks for another window, which the program creates. */
    void newWindowRequested();

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void changeEvent(QEvent *event) override;
    void moveEvent(QMoveEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

    /** @brief Saves the sessions, and asks about them where needed. The window stays open if one of them stays. */
    void closeEvent(QCloseEvent *event) override;

private:
    void CreateParts();
    void ConnectParts();
    void ConnectFileMenu();
    void ConnectTabActions();
    void ConnectOtherMenus();
    void ConnectSettingsMenu();
    void CreateToolbar();

    /** @brief Shows what a session reports, also while its tab is not selected. */
    void ConnectSession(LogSession *session, LogSessionView *view);

    /** @brief Returns the actions behind the buttons of a tab. */
    [[nodiscard]] TabCommands CreateTabCommands(LogSession *session, LogSessionView *view);

    /** @brief Creates the page that a tab shows while nothing is open in it. */
    [[nodiscard]] StartPage *CreateStartPage();

    /** @brief Closes a session and leaves its tab empty. */
    void ClearTab(LogSession *session);

    /** @brief Closes one tab after another, and stops at the first one that the user wants to keep. */
    void CloseTabs(const QList<LogSession *> &sessions);

    /** @brief Closes a tab, or empties it if it is the only one. Returns whether the user let it go. */
    bool CloseTab(int index);

    void OnActiveTabChanged();
    void BindParts(LogSession *session, LogSessionView *view);

    /** @brief Shows the messages that arrived while the tab was not selected. */
    void ShowPendingMessages();

    /** @brief Shows a message at once if the tab is selected, and otherwise when it is selected. */
    void ShowStatus(LogSession *session, const QString &message);
    void ShowFailure(LogSession *session, const QString &title, const QString &message);

    void UpdateTitle();

    /** @brief Disables what must not happen while the selected tab is reading a log. */
    void UpdateActions();

    /** @brief Shows the areas to drop on, if the dragged files are over the part of the window that they cover. */
    void OfferDropAreas(const QDragMoveEvent &event);
    void FillViewMenu();

    /** @brief Tells macOS which entries belong into the menu of the application, so that it does not guess. */
    void SetMenuRoles();
    void SelectAll() const;
    void ShowRegexTemplates();
    void ShowShortcuts();
    void ApplyWindowChrome(const QByteArray &geometry, const QByteArray &dockState);

    std::unique_ptr<Ui::MainWindow> mUi;
    WindowServices mServices;
    std::vector<SavedSession> mClosedSessions;

    SessionTabs *mTabs = nullptr;
    SessionArchive *mArchive = nullptr;
    SessionOpener *mOpener = nullptr;
    DropAreas *mDropAreas = nullptr;
    ProgressPresenter *mProgress = nullptr;
    ThemedIcons *mIcons = nullptr;
    StreamControls *mStreamControls = nullptr;
    FilterController *mFilterController = nullptr;
    ColumnMenus *mColumnMenus = nullptr;
    WindowDocks *mDocks = nullptr;
    FindBar *mFindBar = nullptr;
    PaneNavigator *mPaneNavigator = nullptr;
    FindController *mFindController = nullptr;
    RowActions *mRowActions = nullptr;
    RotationActions *mRotationActions = nullptr;
    ExportActions *mExportActions = nullptr;
    HighlightRulesController *mHighlightRules = nullptr;
    StatusPanel *mStatusPanel = nullptr;
    QAction *mToggleToolbar = nullptr;

    PreferencesEditor *mPreferencesEditor = nullptr;
    // These two are created when the user opens them for the first time.
    RegexTemplatesEditor *mRegexTemplatesEditor = nullptr;
    ShortcutsDialog *mShortcutsDialog = nullptr;
};

} // namespace logapp
