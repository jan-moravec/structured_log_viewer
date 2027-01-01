/**
 * @brief Pauses, follows and stops the live tail of the selected tab.
 *
 * StreamControls connects the actions of the Stream menu to the session and the table of the selected tab, and shows
 * the same actions in a toolbar while that tab is a live tail. One set of actions serves all tabs, so their checked
 * state is taken from the session whenever another tab is selected. A pause that an export makes for itself does not
 * check the Pause button. Pause and Stop are off until such an export has ended. The user can hide the toolbar, and
 * that choice is kept in the settings for all windows.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <QObject>
#include <QPointer>
#include <QTimer>

class QAction;
class QMainWindow;
class QToolBar;

namespace logapp
{

class LogSession;
class LogSessionView;
class AppSettings;
class ThemedIcons;

/** @brief The controls for live tails of one window. */
class StreamControls : public QObject
{
    Q_OBJECT

public:
    /** @brief The actions of the Stream menu. All of them are needed. */
    struct Actions
    {
        QAction *pause = nullptr;
        QAction *follow = nullptr;
        QAction *stop = nullptr;
    };

    /** @brief Adds the toolbar to the window, which also becomes the parent. It is hidden until a live tail is bound.
     */
    StreamControls(const Actions &actions, AppSettings &settings, ThemedIcons &icons, QMainWindow *window);

    /** @brief Controls a session and its view until the next call. */
    void Bind(LogSession *session, LogSessionView *view);

    /** @brief Takes the state of the actions, the toolbar and the timer from the session. */
    void Refresh();

    [[nodiscard]] QToolBar *Toolbar() const noexcept
    {
        return mToolbar;
    }

    /** @brief Returns the menu entry that shows or hides the toolbar. It is off while the tab has no running stream. */
    [[nodiscard]] QAction *ToolbarToggle() const noexcept
    {
        return mToolbarToggle;
    }

signals:
    /** @brief Emitted once per second while a live tail is shown, for everything that shows its age or its size. */
    void ticked();

private:
    /** @brief Shows the newest row, unless the user reads older ones. */
    void ScrollToNewestRowIfFollowing();

    /** @brief Connects the table, where scrolling also starts and stops to follow. */
    void ConnectView();

    Actions mActions;
    AppSettings &mSettings;
    QAction *mToolbarToggle = nullptr;
    QToolBar *mToolbar = nullptr;
    QTimer mTicker;
    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
    ScopedConnections mConnections;
};

} // namespace logapp
