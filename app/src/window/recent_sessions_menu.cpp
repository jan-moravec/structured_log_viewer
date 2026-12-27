#include "window/recent_sessions_menu.hpp"

#include "session/session_history_manager.hpp"
#include "support/menu_text.hpp"

#include <QAction>
#include <QDateTime>
#include <QLatin1Char>
#include <QList>
#include <QMenu>
#include <QStringList>

#include <algorithm>
#include <chrono>

namespace
{

/** Says how long ago something was, or on which day if that is more than a month. */
QString FormatAge(qint64 millisecondsSinceEpoch)
{
    if (millisecondsSinceEpoch <= 0)
    {
        return {};
    }
    const QDateTime time = QDateTime::fromMSecsSinceEpoch(millisecondsSinceEpoch);
    // The clock can have been set back since then.
    const std::chrono::milliseconds age = std::max(QDateTime::currentDateTime() - time, std::chrono::milliseconds(0));
    if (age < std::chrono::minutes(1))
    {
        return RecentSessionsMenu::tr("just now");
    }
    if (age < std::chrono::hours(1))
    {
        const auto minutes = std::chrono::floor<std::chrono::minutes>(age).count();
        return minutes == 1 ? RecentSessionsMenu::tr("1 minute ago")
                            : RecentSessionsMenu::tr("%1 minutes ago").arg(minutes);
    }
    if (age < std::chrono::days(1))
    {
        const auto hours = std::chrono::floor<std::chrono::hours>(age).count();
        return hours == 1 ? RecentSessionsMenu::tr("1 hour ago") : RecentSessionsMenu::tr("%1 hours ago").arg(hours);
    }
    constexpr std::chrono::days LONGEST_AGE(30);
    if (age < LONGEST_AGE)
    {
        const auto days = std::chrono::floor<std::chrono::days>(age).count();
        return days == 1 ? RecentSessionsMenu::tr("1 day ago") : RecentSessionsMenu::tr("%1 days ago").arg(days);
    }
    return time.toString(QStringLiteral("yyyy-MM-dd"));
}

QString ToolTip(const RecentSessionEntry &entry)
{
    QStringList lines;
    QString source = entry.primaryLocator;
    if (entry.fileCount > 1)
    {
        source += RecentSessionsMenu::tr(" (+ %1 more)").arg(entry.fileCount - 1);
    }
    lines << source << FormatAge(entry.timestampMsEpoch);
    lines.removeAll(QString());
    return lines.join(QLatin1Char('\n'));
}

} // namespace

RecentSessionsMenu::RecentSessionsMenu(QMenu *menu, SessionHistoryManager *history)
    : QObject(menu), mMenu(menu), mHistory(history)
{
    mMenu->setToolTipsVisible(true);
    connect(mMenu, &QMenu::aboutToShow, this, &RecentSessionsMenu::Fill);
}

void RecentSessionsMenu::Fill()
{
    mMenu->clear();
    if (mHistory == nullptr)
    {
        AddNote(tr("(history unavailable)"));
        return;
    }
    const QList<RecentSessionEntry> entries = mHistory->List();
    if (entries.isEmpty())
    {
        AddNote(tr("(no recent sessions)"));
        return;
    }
    for (const RecentSessionEntry &entry : entries)
    {
        QAction *const action =
            mMenu->addAction(logapp::LiteralMenuText(entry.label.isEmpty() ? entry.uuid : entry.label));
        if (const QString toolTip = ToolTip(entry); !toolTip.isEmpty())
        {
            action->setToolTip(toolTip);
        }
        connect(action, &QAction::triggered, this, [this, uuid = entry.uuid] { emit sessionChosen(uuid); });
    }
    mMenu->addSeparator();
    connect(mMenu->addAction(tr("Clear Recent Sessions")), &QAction::triggered, this, [this] {
        mHistory->Clear();
        emit cleared();
    });
}

void RecentSessionsMenu::AddNote(const QString &text)
{
    mMenu->addAction(text)->setEnabled(false);
}
