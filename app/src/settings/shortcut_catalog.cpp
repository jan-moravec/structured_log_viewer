#include "settings/shortcut_catalog.hpp"

#include <QAction>
#include <QCoreApplication>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QSet>

#include <algorithm>

namespace shortcut_catalog
{
namespace
{
/** Removes the marks for access keys. A doubled ampersand stands for a real one and becomes one. */
QString CleanAccelerators(const QString &raw)
{
    if (!raw.contains(QLatin1Char('&')))
    {
        return raw;
    }
    constexpr QChar SENTINEL{0x1A};
    QString out = raw;
    out.replace(QStringLiteral("&&"), QString(SENTINEL));
    out.remove(QLatin1Char('&'));
    out.replace(SENTINEL, QLatin1Char('&'));
    return out;
}

bool IsListable(const QAction *action)
{
    if (action == nullptr || action->isSeparator())
    {
        return false;
    }
    if (action->shortcut().isEmpty())
    {
        return false;
    }
    return !action->text().isEmpty();
}

void AppendEntry(Group &group, const QAction *action)
{
    Entry entry;
    entry.text = CleanAccelerators(action->text());
    entry.shortcut = action->shortcut().toString(QKeySequence::NativeText);
    group.entries.append(std::move(entry));
}

/** Fills columns from the first group on and starts a new one when the next group does not fit. */
QList<qsizetype> FillColumns(const QList<int> &heights, int gap, int columnHeight)
{
    QList<qsizetype> counts;
    int used = 0;
    for (const int height : heights)
    {
        if (!counts.isEmpty() && used + gap + height <= columnHeight)
        {
            ++counts.last();
            used += gap + height;
        }
        else
        {
            counts.append(1);
            used = height;
        }
    }
    return counts;
}
} // namespace

QList<Group> Build(const QMainWindow *root)
{
    QList<Group> result;
    if (root == nullptr)
    {
        return result;
    }

    QSet<const QAction *> claimed;

    if (const auto *bar = root->menuBar(); bar != nullptr)
    {
        for (const QAction *menuAction : bar->actions())
        {
            const QMenu *menu = menuAction->menu();
            if (menu == nullptr)
            {
                continue;
            }
            Group group;
            group.title = CleanAccelerators(menu->title());
            for (const QAction *action : menu->actions())
            {
                if (!IsListable(action))
                {
                    continue;
                }
                AppendEntry(group, action);
                claimed.insert(action);
            }
            if (!group.entries.isEmpty())
            {
                result.append(std::move(group));
            }
        }
    }

    // Some actions belong to the window and to no menu, such as the ones that set an anchor. Searching all children
    // would also find the actions of dialogs.
    Group other;
    other.title = QCoreApplication::translate("shortcut_catalog", "Other");
    for (const QAction *action : root->actions())
    {
        if (!IsListable(action) || claimed.contains(action))
        {
            continue;
        }
        AppendEntry(other, action);
    }
    if (!other.entries.isEmpty())
    {
        result.append(std::move(other));
    }

    return result;
}

QList<qsizetype> SplitIntoColumns(const QList<int> &heights, int gap, int availableHeight, qsizetype maxColumns)
{
    if (heights.isEmpty())
    {
        return {};
    }
    const qsizetype allowed = std::max<qsizetype>(maxColumns, 1);
    int totalHeight = gap * static_cast<int>(heights.size() - 1);
    for (const int height : heights)
    {
        totalHeight += height;
    }

    // Fewer columns for a larger height, so a search between the two limits finds the smallest height that needs no
    // more columns than the available height does.
    const qsizetype columns = std::min(FillColumns(heights, gap, availableHeight).size(), allowed);
    int low = 1;
    int high = totalHeight;
    while (low < high)
    {
        const int middle = low + ((high - low) / 2);
        if (FillColumns(heights, gap, middle).size() <= columns)
        {
            high = middle;
        }
        else
        {
            low = middle + 1;
        }
    }
    return FillColumns(heights, gap, high);
}
} // namespace shortcut_catalog
