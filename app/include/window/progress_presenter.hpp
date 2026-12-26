/**
 * @brief Shows how far the files of a window are opened and exported.
 *
 * Every tab with a running operation shows a strip with a Cancel button. The selected tab also gets a small dialog if
 * its operation takes longer than a moment. ProgressPresenter follows the SessionLoader and the SessionExporter of each
 * session, so nothing else in the window has to know when an operation starts or ends.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

#include <optional>
#include <vector>

class LogSession;
class LogSessionView;
class QProgressDialog;
class QWidget;

/**
 * @brief The progress display of one window.
 *
 * The rows of a tab are disabled while its operation runs, because the worker reads them or is about to add more.
 */
class ProgressPresenter : public QObject
{
    Q_OBJECT

public:
    /** @brief Creates the display of a window, which also becomes its parent. */
    explicit ProgressPresenter(QWidget *window);

    /** @brief Follows a session of the window and shows its progress in the given view. */
    void AddSession(LogSession *session, LogSessionView *view);

    /** @brief Stops to follow a session. Call it before its tab is deleted. */
    void RemoveSession(const LogSession *session);

    /** @brief Sets the session of the selected tab, which is the one that the dialog is about. */
    void SetActiveSession(const LogSession *session);

    /** @brief Turns the dialog on or off. The strips in the tabs always show. */
    void SetDialogEnabled(bool enabled);

private:
    /** @brief What the display says about one operation. */
    struct Operation
    {
        QString title;
        QString label;
        /** @brief From 0 to 100, or -1 when it is not known. */
        int percent = -1;
    };

    /** @brief One session with its view. */
    struct Entry
    {
        QPointer<LogSession> session;
        QPointer<LogSessionView> view;
        ScopedConnections connections;
        /** @brief Runs while an operation does. */
        QElapsedTimer runningFor;
        /** @brief Whether the user cancelled the running operation. It may still take a moment to stop. */
        bool cancelled = false;
    };

    /** @brief The operation that runs in a session, or nullopt. */
    [[nodiscard]] static std::optional<Operation> DescribeOperation(const LogSession &session);

    /** @brief Shows the current progress everywhere. */
    void Refresh();

    /** @brief Shows, updates or hides the dialog. */
    void RefreshDialog(const Entry *entry, const std::optional<Operation> &operation);

    /** @brief Asks the operation of a session to stop. */
    void Cancel(const LogSession *session);

    QWidget *mWindow = nullptr;
    std::vector<Entry> mEntries;
    const LogSession *mActiveSession = nullptr;
    // The workers only store their progress, so it has to be read from time to time.
    QTimer mPollTimer;
    bool mDialogEnabled = true;
    // Created when it is shown for the first time.
    QProgressDialog *mDialog = nullptr;
};
