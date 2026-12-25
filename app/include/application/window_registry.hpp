/**
 * @brief Owns the main windows of the application and remembers what to restore after a quit.
 *
 * The application can show several main windows. Files from another launch or from the operating system need a window
 * that is open, and quitting has to save the windows that it closed. A window destroys itself when it is closed, which
 * is before the application saves its state, so WindowRegistry keeps the state a window had when it closed. It drops
 * that state again if the application goes on, because the user then closed only that window.
 *
 * Used by the program entry point. It must be destroyed before the theme and the session history that the windows use.
 */
#pragma once

#include "session/workspace_persistence.hpp"

#include <QObject>
#include <QPointer>

#include <vector>

class MainWindow;

class WindowRegistry : public QObject
{
    Q_OBJECT

public:
    explicit WindowRegistry(QObject *parent = nullptr);
    ~WindowRegistry() override;

    WindowRegistry(const WindowRegistry &) = delete;
    WindowRegistry &operator=(const WindowRegistry &) = delete;
    WindowRegistry(WindowRegistry &&) = delete;
    WindowRegistry &operator=(WindowRegistry &&) = delete;

    /**
     * @brief Takes ownership of a window, and of every window that is later opened from it.
     *
     * The window is destroyed when it is closed.
     */
    void Add(MainWindow *window);

    /** @brief Returns the windows that are not closed, oldest first. */
    [[nodiscard]] std::vector<MainWindow *> OpenWindows() const;

    /** @brief Returns the window that should receive files: the active one, or else any open one. Null if none is open.
     */
    [[nodiscard]] MainWindow *WindowForFiles() const;

    /**
     * @brief Returns the windows to restore on the next start, oldest first.
     *
     * These are the open windows and those that the quit closed. Call it while the application quits.
     */
    [[nodiscard]] std::vector<logapp::persistence::WorkspaceWindow> WindowsToRestore() const;

private:
    struct Entry
    {
        QPointer<MainWindow> window;
        bool isClosed = false;
        /** @brief The state when the window closed. Unused while it is open. */
        logapp::persistence::WorkspaceWindow snapshot;
    };

    void OnWindowClosed(const MainWindow *window, const logapp::persistence::WorkspaceWindow &snapshot);
    void OnWindowDestroyed();

    std::vector<Entry> mEntries;
};
