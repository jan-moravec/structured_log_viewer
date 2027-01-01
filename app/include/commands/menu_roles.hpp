/**
 * @brief Keeps macOS from moving menu entries because of their names.
 *
 * macOS shows Quit, Preferences and About in the menu of the application. Qt finds these entries by their role, and
 * guesses from the text of an entry without one. That would also move an entry that is named after a column or a
 * filter, such as "setup". MenuRoles watches the menus of a window and gives every entry a fixed role as it is added.
 */
#pragma once

#include <QObject>

class QAction;
class QWidget;

namespace logapp
{

/** @brief Gives the entries of menus the role NoRole, unless they already have another one. */
class MenuRoles : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    /** @brief Covers the entries that a menu or a menu bar has, the ones that it gets later, and those of its submenus.
     */
    void Watch(QWidget *menu);

    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void Settle(QAction *entry);
};

} // namespace logapp
