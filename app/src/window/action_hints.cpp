#include "window/action_hints.hpp"

#include <QAction>
#include <QKeySequence>
#include <QLatin1Char>
#include <QList>
#include <QString>
#include <QWidget>

namespace logapp
{

void AddActionHints(const QWidget &window)
{
    const QList<QAction *> actions = window.findChildren<QAction *>();
    for (QAction *const action : actions)
    {
        if (action->isSeparator())
        {
            continue;
        }
        // Qt derives a missing tooltip from the text of the action, without the markers for the keyboard.
        const QString shortcut = action->shortcut().toString(QKeySequence::NativeText);
        if (!shortcut.isEmpty() && !action->toolTip().contains(shortcut, Qt::CaseInsensitive))
        {
            action->setToolTip(QStringLiteral("%1 (%2)").arg(action->toolTip(), shortcut));
        }
        if (action->statusTip().isEmpty())
        {
            action->setStatusTip(action->toolTip());
        }
    }
}

} // namespace logapp
