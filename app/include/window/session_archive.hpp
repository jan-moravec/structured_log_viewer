/**
 * @brief Saves the sessions of a window: to files the user chooses, before they are closed, and for the next start.
 *
 * SessionArchive decides with the session whether closing it needs a question, and asks it. It also turns the tabs
 * into the records of a saved window and brings them back.
 */
#pragma once

#include "session/saved_window.hpp"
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
     * A session that can be opened again also moves to the top of Recent Sessions.
     *
     * @return Whether the session may go. It stays if the user cancelled, or if its changes could not be saved.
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

    /** @brief Describes the tabs for the saved window. */
    [[nodiscard]] std::vector<SavedTab> CaptureTabs() const;

    /**
     * @brief Brings the tabs of a saved window back. The first one goes into the empty tab of the window.
     *
     * A tab counts as being restored until its source is loaded, see LogSession::restoreSettled.
     *
     * @return One text for each tab that could not be opened.
     */
    [[nodiscard]] QStringList RestoreTabs(const std::vector<SavedTab> &tabs);

private:
    [[nodiscard]] bool AskBeforeClose(LogSession *session);

    /** @brief Opens the saved session of a tab. Returns why that failed, or an empty text. */
    [[nodiscard]] QString RestoreTab(LogSession &session, const QString &id) const;

    /** @brief Tells the user that a session stays because it could not be saved. */
    void ShowNotSaved(const QString &outcome) const;

    SessionTabs *mTabs;
    const HighlightRulesDialog *mHighlightRules;
    WindowServices mServices;
    QWidget *mWindow;
};
