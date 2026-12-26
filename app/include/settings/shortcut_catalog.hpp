/**
 * @brief Lists the keyboard shortcuts of a window, sorted by menu.
 *
 * The shortcuts dialog and the start card of an empty tab show the list. It is read from the actions of the window, so
 * it always matches the shortcuts that work.
 */
#pragma once

#include <QKeySequence>
#include <QList>
#include <QString>

QT_BEGIN_NAMESPACE
class QAction;
class QMainWindow;
QT_END_NAMESPACE

namespace shortcut_catalog
{
/** @brief The text of an action without the marks for access keys, and its shortcut as the system writes it. */
struct Entry
{
    QString text;
    QString shortcut;
};

/** @brief The shortcuts of one menu, or those of all actions without a menu. */
struct Group
{
    QString title;
    QList<Entry> entries;
};

/**
 * @brief Collects the shortcuts of a window.
 *
 * The groups follow the menu bar. Actions that belong only to the window come last, under Other.
 */
[[nodiscard]] QList<Group> Build(const QMainWindow *root);

/**
 * @brief Splits a list of groups into columns that fit a given height, for the start card of an empty tab.
 *
 * The groups keep their order and stay whole. When they do not fit into maxColumns columns of that height, the columns
 * get higher, so a small window shows the first groups and cuts off the end.
 *
 * @param heights The height of each group.
 * @param gap The space between two groups of a column.
 * @param availableHeight The height that a column should not exceed.
 * @param maxColumns The number of columns that fit side by side. One is used even if it is less.
 * @return The number of groups in each column. The columns are about equally high.
 */
[[nodiscard]] QList<qsizetype> SplitIntoColumns(
    const QList<int> &heights, int gap, int availableHeight, qsizetype maxColumns
);
} // namespace shortcut_catalog
