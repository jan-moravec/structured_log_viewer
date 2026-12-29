/**
 * @brief Saves the sessions of a window: to files the user chooses, before they are closed, and for the next start.
 *
 * SessionArchive decides with the session whether closing it needs a question, and asks it. It also turns the tabs
 * into the records of WorkspacePersistence and brings them back.
 */
#pragma once

#include "session/workspace_persistence.hpp"
#include "window/window_services.hpp"

#include <QObject>
#include <QString>
#include <QStringList>

#include <vector>

class HighlightRulesDialog;
class LogSession;
class QWidget;
class SessionTabs;

/** @brief Saves and restores the sessions of a window. */
class SessionArchive : public QObject
{
    Q_OBJECT

public:
    /** @brief The rules dialog can hold edits of the session that is closed, and they count as changes. */
    SessionArchive(
        SessionTabs *tabs, const HighlightRulesDialog *highlightRules, WindowServices services, QWidget *window
    );

    /**
     * @brief Saves a session before it is closed or replaced, and asks the user first if that is needed.
     *
     * @return Whether the session may go. It stays if the user cancelled or saving failed.
     */
    [[nodiscard]] bool PrepareClose(LogSession *session);

    /**
     * @brief Asks before a configuration replaces the filters, highlight rules or anchors of an open log.
     *
     * The session is saved first, so that the earlier view is in the recent sessions.
     *
     * @param fileName The configuration, as the question names it.
     * @return Whether the configuration may be applied. It may not if the user cancelled or saving failed.
     */
    [[nodiscard]] bool PrepareConfiguration(LogSession *session, const QString &fileName);

    /** @brief Does the same for all tabs, and stops at the first one that stays. */
    [[nodiscard]] bool PrepareCloseAll();

    /** @brief The part of the question before closing that says what Save does not keep. Empty if it keeps all. */
    [[nodiscard]] static QString CloseExplanation(const LogSession &session);

    /** @brief Saves a session to a file that the user chooses. Returns whether it was saved. */
    bool SaveSession(LogSession *session);

    /** @brief Saves the columns of a session to a file that the user chooses, without its files and filters. */
    void SaveColumns(LogSession *session);

    /** @brief Saves all sessions, so that the next start can bring them back. */
    void SaveForRestart();

    /** @brief Does the same when the window closes. Leaves out sessions that the user chose not to save. */
    void SaveOnClose();

    /** @brief Describes the tabs for the next start. */
    [[nodiscard]] std::vector<logapp::persistence::WorkspaceTab> CaptureTabs() const;

    /**
     * @brief Brings the tabs of an earlier run back. The first one goes into the empty tab of the window.
     *
     * @param snapshotFolder The copies of the sessions that belong to the saved workspace. A session without a copy
     * comes from the history.
     * @return One text for each tab that could not be opened.
     */
    [[nodiscard]] QStringList RestoreTabs(
        const std::vector<logapp::persistence::WorkspaceTab> &tabs, const QString &snapshotFolder = {}
    );

private:
    [[nodiscard]] bool AskBeforeClose(LogSession *session);

    /** @brief Opens the saved session of a tab. Returns why that failed, or an empty text. */
    [[nodiscard]] QString RestoreTab(
        const LogSession &session, const logapp::persistence::WorkspaceTab &tab, const QString &snapshotFolder
    ) const;

    SessionTabs *mTabs;
    const HighlightRulesDialog *mHighlightRules;
    WindowServices mServices;
    QWidget *mWindow;
};
