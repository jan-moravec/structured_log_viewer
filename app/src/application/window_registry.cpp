#include "application/window_registry.hpp"

#include "window/main_window.hpp"

#include <QApplication>

#include <algorithm>
#include <vector>

namespace logapp
{

WindowRegistry::WindowRegistry(QObject *parent)
    : QObject(parent)
{
}

WindowRegistry::~WindowRegistry()
{
    for (const Entry &entry : mEntries)
    {
        if (entry.window != nullptr)
        {
            // The entry must not change while the loop reads it.
            entry.window->disconnect(this);
            delete entry.window.data();
        }
    }
}

void WindowRegistry::Add(MainWindow *window)
{
    window->setAttribute(Qt::WA_DeleteOnClose);
    mEntries.emplace_back().window = window;
    connect(window, &MainWindow::windowClosed, this, [this, window](const SavedWindow &snapshot) {
        OnWindowClosed(window, snapshot);
    });
    connect(window, &QObject::destroyed, this, &WindowRegistry::OnWindowDestroyed);
}

std::vector<MainWindow *> WindowRegistry::OpenWindows() const
{
    std::vector<MainWindow *> windows;
    for (const Entry &entry : mEntries)
    {
        if (!entry.isClosed && entry.window != nullptr)
        {
            windows.push_back(entry.window.data());
        }
    }
    return windows;
}

MainWindow *WindowRegistry::WindowForFiles() const
{
    const std::vector<MainWindow *> windows = OpenWindows();
    auto *const active = qobject_cast<MainWindow *>(QApplication::activeWindow());
    if (std::ranges::find(windows, active) != windows.end())
    {
        return active;
    }
    return windows.empty() ? nullptr : windows.front();
}

std::vector<SavedWindow> WindowRegistry::WindowsToRestore() const
{
    std::vector<SavedWindow> snapshots;
    for (const Entry &entry : mEntries)
    {
        if (entry.isClosed)
        {
            snapshots.push_back(entry.snapshot);
        }
        else if (entry.window != nullptr)
        {
            snapshots.push_back(entry.window->CaptureWindow());
        }
    }
    return snapshots;
}

void WindowRegistry::OnWindowClosed(MainWindow *window, const SavedWindow &snapshot)
{
    const auto entry =
        std::ranges::find_if(mEntries, [window](const Entry &candidate) { return candidate.window == window; });
    if (entry != mEntries.end())
    {
        entry->isClosed = true;
        entry->snapshot = snapshot;
        entry->sessions = window->TakeClosedSessions();
    }
}

void WindowRegistry::OnWindowDestroyed()
{
    // Qt destroys a closed window only after everything that closed it has finished. A quit closes all windows by then,
    // so a window that is still open means that the user closed the others one at a time, or that the quit was refused.
    if (OpenWindows().empty())
    {
        return;
    }
    if (std::erase_if(mEntries, [](const Entry &entry) { return entry.isClosed || entry.window == nullptr; }) > 0)
    {
        emit closedWindowDropped();
    }
}

} // namespace logapp
