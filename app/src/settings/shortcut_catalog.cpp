#include "settings/shortcut_catalog.hpp"

#include <QAction>
#include <QCoreApplication>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QSet>

#include <algorithm>

namespace logapp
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

void AppendEntry(ShortcutGroup &group, const QAction *action)
{
    ShortcutEntry entry;
    entry.text = CleanAccelerators(action->text());
    entry.shortcut = action->shortcut().toString(QKeySequence::NativeText);
    group.entries.append(std::move(entry));
}

/** Adds the entries of a menu. If all entries of a submenu have shortcuts, it is one line with the first and last. */
// NOLINTNEXTLINE(misc-no-recursion): menus are nested only a few levels deep.
void AppendMenu(ShortcutGroup &group, const QMenu *menu, QSet<const QAction *> &claimed)
{
    for (const QAction *const action : menu->actions())
    {
        if (const QMenu *const submenu = action->menu(); submenu != nullptr)
        {
            const QList<QAction *> actions = submenu->actions();
            if (actions.isEmpty() || !std::ranges::all_of(actions, IsListable))
            {
                AppendMenu(group, submenu, claimed);
                continue;
            }
            group.entries.append({
                .text = CleanAccelerators(submenu->title()),
                .shortcut = QStringLiteral("%1 \u2026 %2")
                                .arg(
                                    actions.first()->shortcut().toString(QKeySequence::NativeText),
                                    actions.last()->shortcut().toString(QKeySequence::NativeText)
                                ),
            });
            claimed.unite(QSet<const QAction *>(actions.begin(), actions.end()));
        }
        else if (IsListable(action))
        {
            AppendEntry(group, action);
            claimed.insert(action);
        }
    }
}
} // namespace

QList<ShortcutGroup> BuildShortcutGroups(const QMainWindow *root)
{
    QList<ShortcutGroup> result;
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
            ShortcutGroup group;
            group.title = CleanAccelerators(menu->title());
            AppendMenu(group, menu, claimed);
            if (!group.entries.isEmpty())
            {
                result.append(std::move(group));
            }
        }
    }

    // An action can belong to the window and to no menu. Searching all children
    // would also find the actions of dialogs.
    ShortcutGroup other;
    other.title = QCoreApplication::translate("ShortcutCatalog", "Other");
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

    // Keys that a panel handles itself, so no action has them.
    const auto tr = [](const char *text) { return QCoreApplication::translate("ShortcutCatalog", text); };
    const auto key = [](Qt::Key code) { return QKeySequence(code).toString(QKeySequence::NativeText); };
    result.append({
        .title = tr("Table and Histogram"),
        .entries = {
            {.text = tr("Show the Record Details of a Row"), .shortcut = key(Qt::Key_Return)},
            {
                .text = tr("Choose a Bar of the Histogram"),
                .shortcut = QStringLiteral("%1, %2, %3, %4")
                                .arg(key(Qt::Key_Left), key(Qt::Key_Right), key(Qt::Key_Home), key(Qt::Key_End)),
            },
            {.text = tr("Go to the Rows of the Chosen Bar"), .shortcut = key(Qt::Key_Return)},
            {.text = tr("Open the Menu of the Chosen Bar"), .shortcut = key(Qt::Key_Menu)},
        },
    });

    return result;
}

} // namespace logapp
