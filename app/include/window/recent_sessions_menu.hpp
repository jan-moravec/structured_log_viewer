/**
 * @brief Fills the menu with the sessions that were opened before.
 *
 * The list belongs to the SessionHistoryManager, which all windows share, so the menu is filled each time it opens.
 */
#pragma once

#include <QObject>
#include <QString>

class QMenu;
class SessionHistoryManager;

/** @brief The Recent Sessions menu of a window. */
class RecentSessionsMenu : public QObject
{
    Q_OBJECT

public:
    /** @brief Fills the menu from the history each time it opens. The history must outlive the menu. */
    RecentSessionsMenu(QMenu *menu, SessionHistoryManager &history);

signals:
    void sessionChosen(const QString &uuid);

    /** @brief The user cleared the list. A session that is open must not be saved under its old entry any more. */
    void cleared();

private:
    void Fill();

    /** @brief Adds an entry that only says something. */
    void AddNote(const QString &text);

    QMenu *mMenu;
    SessionHistoryManager *mHistory;
};
