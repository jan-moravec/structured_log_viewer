/**
 * @brief Fills the menu with the sessions that were opened before.
 *
 * The list belongs to the SessionStore, which all windows share, so the menu is filled each time it opens.
 */
#pragma once

#include <QObject>
#include <QString>

class QMenu;

namespace logapp
{

class SessionStore;

/** @brief The Recent Sessions menu of a window. */
class RecentSessionsMenu : public QObject
{
    Q_OBJECT

public:
    /** @brief Fills the menu from the store each time it opens. The store must outlive the menu. */
    RecentSessionsMenu(QMenu *menu, SessionStore &store);

signals:
    void sessionChosen(const QString &id);

private:
    void Fill();

    /** @brief Adds an entry that only says something. */
    void AddNote(const QString &text);

    QMenu *mMenu;
    SessionStore *mStore;
};

} // namespace logapp
