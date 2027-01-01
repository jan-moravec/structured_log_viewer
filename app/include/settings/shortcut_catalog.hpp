/**
 * @brief Lists the keyboard shortcuts of a window, sorted by menu.
 *
 * The shortcuts dialog shows the list. It is read from the actions of the window, so it always matches the shortcuts
 * that work.
 */
#pragma once

#include <QKeySequence>
#include <QList>
#include <QString>

QT_BEGIN_NAMESPACE
class QAction;
class QMainWindow;
QT_END_NAMESPACE

namespace logapp
{

/** @brief The text of an action without the marks for access keys, and its shortcut as the system writes it. */
struct ShortcutEntry
{
    QString text;
    QString shortcut;
};

/** @brief The shortcuts of one menu, or those of all actions without a menu. */
struct ShortcutGroup
{
    QString title;
    QList<ShortcutEntry> entries;
};

/**
 * @brief Collects the shortcuts of a window.
 *
 * The groups follow the menu bar. Actions that belong only to the window come last, under Other.
 */
[[nodiscard]] QList<ShortcutGroup> BuildShortcutGroups(const QMainWindow *root);

} // namespace logapp
