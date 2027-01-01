#include "support/disabled_reason.hpp"

#include <QAction>
#include <QLatin1Char>
#include <QVariant>

namespace logapp
{

namespace
{

constexpr auto REASON = "disabledReason";
constexpr auto NORMAL_TOOL_TIP = "enabledToolTip";
constexpr auto NORMAL_STATUS_TIP = "enabledStatusTip";

} // namespace

void SetDisabledReason(QAction *action, const QString &reason)
{
    const QString before = DisabledReason(action);
    action->setEnabled(reason.isEmpty());
    if (reason == before)
    {
        return;
    }
    if (before.isEmpty())
    {
        action->setProperty(NORMAL_TOOL_TIP, action->toolTip());
        action->setProperty(NORMAL_STATUS_TIP, action->statusTip());
    }
    action->setProperty(REASON, reason);
    const QString toolTip = action->property(NORMAL_TOOL_TIP).toString();
    action->setToolTip(reason.isEmpty() ? toolTip : toolTip + QLatin1Char('\n') + reason);
    action->setStatusTip(reason.isEmpty() ? action->property(NORMAL_STATUS_TIP).toString() : reason);
}

QString DisabledReason(const QAction *action)
{
    return action->property(REASON).toString();
}

} // namespace logapp
