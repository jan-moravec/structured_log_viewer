/**
 * @brief The tabs of a window. Each tab has a session and the view that shows it.
 *
 * SessionTabs creates and deletes the sessions of a window and knows which one is selected. It also writes the titles
 * of the tabs, and lets the user rename and reorder them. It does not ask about unsaved
 * changes: SessionArchive does that before the window removes a tab.
 */
#pragma once

#include "session/log_session_presentation.hpp"
#include "tabs/tab_notices.hpp"
#include "tabs/window_services.hpp"

#include <QPointer>
#include <QString>
#include <QTabWidget>

#include <vector>

class QEvent;
class QLineEdit;
class QStackedWidget;
class QWidget;

namespace logapp
{

class LogSession;
class LogSessionView;

/** @brief The tab widget of a main window. It always has at least one tab. */
class SessionTabs : public QTabWidget
{
    Q_OBJECT

public:
    /** @brief Creates the widget with one empty tab. */
    SessionTabs(WindowServices services, QWidget *parent);

    /** @brief Stops everything that the sessions are doing and deletes them. */
    ~SessionTabs() override;

    SessionTabs(const SessionTabs &) = delete;
    SessionTabs &operator=(const SessionTabs &) = delete;
    SessionTabs(SessionTabs &&) = delete;
    SessionTabs &operator=(SessionTabs &&) = delete;

    /**
     * @brief Adds an empty tab at the end.
     *
     * @param select Whether the new tab becomes the selected one.
     * @param id The identity for the session, if something was already logged under it.
     */
    LogSession *AddTab(bool select = true, SessionInstanceId id = {});

    /** @brief Deletes a tab with everything in it. Does nothing if it is the only one. */
    void RemoveTab(int index);

    /**
     * @brief The messages that wait for tabs which are not selected.
     *
     * The owner of the messages adds them here, and takes them when activeTabChanged reports their tab.
     */
    [[nodiscard]] TabNotices &Notices() noexcept
    {
        return mNotices;
    }

    /** @brief The session of the selected tab. */
    [[nodiscard]] LogSession *ActiveSession() const;
    [[nodiscard]] LogSessionView *ActiveView() const;

    /** @brief Returns null if there is no such tab. */
    [[nodiscard]] LogSession *SessionAt(int index) const;
    [[nodiscard]] LogSessionView *ViewAt(int index) const;

    /** @brief Returns the position of the tab with a session, or -1. */
    [[nodiscard]] int IndexOf(const LogSession *session) const;

    /** @brief The sessions in the order of the tabs. */
    [[nodiscard]] std::vector<LogSession *> Sessions() const;

    /**
     * @brief Puts a widget between the tabs and the selected page.
     *
     * All pages share it. It is as high as it wants to be, and takes no room while it is hidden.
     */
    void SetHeader(QWidget *header);

    /** @brief Selects a tab relative to the selected one. After the last tab comes the first one. */
    void SelectNeighbor(int offset);

    /** @brief Lets the user type a new name into the tab. An empty name brings the name of the source back. */
    void StartRename(int index);
    void CancelRename();

    /** @brief Handles Enter and Escape while a tab is renamed, and the size of the header. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    void tabAdded(LogSession *session, LogSessionView *view);

    /** @brief Announces that a tab is going to be deleted. It is still complete at this time. */
    void tabRemoving(LogSession *session);

    /** @brief Another tab is selected. In contrast to currentChanged this is not sent when the user moves tabs. */
    void activeTabChanged();

private:
    void OnCurrentChanged();

    /** @brief Updates the title and the tooltip of the tab with a session. */
    void RefreshTab(const LogSession *session);

    /** @brief Hides the tab strip while there is only an empty tab without a name. */
    void UpdateStripVisibility();

    void FinishRename(bool accept);

    /** @brief Makes room for the header above the pages and puts it there. */
    void PlaceHeader();

    WindowServices mServices;
    TabNotices mNotices;
    QPointer<LogSessionView> mActiveView;

    QPointer<QWidget> mHeader;
    /** @brief The part of the tab widget that holds the pages. */
    QPointer<QStackedWidget> mPages;

    // Set while the user renames a tab. The seed is the text at the start, which does not become a custom name.
    QPointer<QLineEdit> mRenameEditor;
    QPointer<LogSession> mRenamedSession;
    QString mRenameSeed;
};

} // namespace logapp
