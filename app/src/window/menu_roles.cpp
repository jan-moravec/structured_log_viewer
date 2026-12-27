#include "window/menu_roles.hpp"

#include <QAction>
#include <QActionEvent>
#include <QEvent>
#include <QMenu>

void MenuRoles::Watch(QWidget *menu)
{
    if (menu == nullptr)
    {
        return;
    }
    // Installing the filter again only moves it to the front.
    menu->installEventFilter(this);
    for (QAction *const entry : menu->actions())
    {
        Settle(entry);
    }
}

bool MenuRoles::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::ActionAdded)
    {
        // The menu of the system is filled after this, when the event reaches the menu itself.
        Settle(static_cast<QActionEvent *>(event)->action()); // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
    }
    return QObject::eventFilter(watched, event);
}

void MenuRoles::Settle(QAction *entry)
{
    if (entry->menuRole() == QAction::TextHeuristicRole)
    {
        entry->setMenuRole(QAction::NoRole);
    }
    Watch(entry->menu());
}
