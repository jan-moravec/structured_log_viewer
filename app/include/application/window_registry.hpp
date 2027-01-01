/**
 * @brief Owns the main windows of the application and remembers what to restore after a quit.
 *
 * The application can show several main windows. Files from another launch or from the operating system need a window
 * that is open, and quitting has to save the windows that it closed. A window destroys itself when it is closed, which
 * is before the application saves its state, so WindowRegistry keeps the state a window had when it closed. It drops
 * that state again if the application goes on, because the user then closed only that window.
 *
 * Application uses it. It must be destroyed before the theme that the windows use.
 */
#pragma once

#include "session/saved_window.hpp"
#include "session/session_store.hpp"

#include <QObject>
#include <QPointer>

#include <vector>

namespace logapp
{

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
     * @brief Takes ownership of a window, which is destroyed when it is closed.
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
    [[nodiscard]] std::vector<SavedWindow> WindowsToRestore() const;

signals:
    /** @brief A closed window is not to be restored any more. */
    void closedWindowDropped();

private:
    struct Entry
    {
        QPointer<MainWindow> window;
        bool isClosed = false;
        /** @brief The state when the window closed. Unused while it is open. */
        SavedWindow snapshot;
        /** @brief Keeps the sessions of the snapshot saved. */
        std::vector<SavedSession> sessions;
    };

    void OnWindowClosed(MainWindow *window, const SavedWindow &snapshot);
    void OnWindowDestroyed();

    std::vector<Entry> mEntries;
};

} // namespace logapp
