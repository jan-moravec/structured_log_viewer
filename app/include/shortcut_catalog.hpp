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
/// One row in a `Group`: cleaned action text and its native shortcut.
struct Entry
{
    QString text;
    QString shortcut;
};

/// A heading (usually a menu title, or "Other") and its shortcut rows.
struct Group
{
    QString title;
    QList<Entry> entries;
};

/// Builds one `Group` per menu in declaration order, plus a trailing
/// "Other" group for window-level orphan actions. Skips separators
/// and actions without a shortcut, and strips `&` accelerator markers.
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
