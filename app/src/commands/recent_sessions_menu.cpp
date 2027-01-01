#include "commands/recent_sessions_menu.hpp"

#include "session/recent_session_list.hpp"
#include "session/session_store.hpp"
#include "support/menu_text.hpp"
#include "theme/icon_loader.hpp"

#include <QAction>
#include <QDateTime>
#include <QIcon>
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

QString ToolTip(const RecentSession &entry)
{
    QStringList lines;
    QString source = entry.path;
    if (entry.fileCount > 1)
    {
        source += RecentSessionsMenu::tr(" (+ %1 more)").arg(entry.fileCount - 1);
    }
    lines << source;
    switch (entry.kind)
    {
    case RecentSession::Kind::FollowedFile:
        lines << RecentSessionsMenu::tr("Reads the file as it is now and follows it.");
        break;
    case RecentSession::Kind::NetworkStream:
        lines << RecentSessionsMenu::tr(
            "Listens on the address again. The table starts empty. To keep lines, use Export Session Bundle."
        );
        break;
    case RecentSession::Kind::Files:
        break;
    }
    lines << FormatAge(entry.listedAt);
    lines.removeAll(QString());
    return lines.join(QLatin1Char('\n'));
}

/** The icon of the action that opens such a source. A session of files has none. */
QIcon Icon(RecentSession::Kind kind, const QWidget *menu)
{
    switch (kind)
    {
    case RecentSession::Kind::FollowedFile:
        return icon_loader::MakeThemedIcon(QStringLiteral(":/icons/scroll-text.svg"), menu);
    case RecentSession::Kind::NetworkStream:
        return icon_loader::MakeThemedIcon(QStringLiteral(":/icons/radio-tower.svg"), menu);
    case RecentSession::Kind::Files:
        break;
    }
    return {};
}

} // namespace

RecentSessionsMenu::RecentSessionsMenu(QMenu *menu, SessionStore &store)
    : QObject(menu), mMenu(menu), mStore(&store)
{
    mMenu->setToolTipsVisible(true);
    connect(mMenu, &QMenu::aboutToShow, this, &RecentSessionsMenu::Fill);
}

void RecentSessionsMenu::Fill()
{
    mMenu->clear();
    const QList<RecentSession> entries = logapp::OnePerLiveSource(mStore->Recent());
    if (entries.isEmpty())
    {
        AddNote(tr("(no recent sessions)"));
        return;
    }
    for (const RecentSession &entry : entries)
    {
        QAction *const action =
            mMenu->addAction(Icon(entry.kind, mMenu), logapp::LiteralMenuText(logapp::RecentSessionName(entry)));
        if (const QString toolTip = ToolTip(entry); !toolTip.isEmpty())
        {
            action->setToolTip(toolTip);
        }
        connect(action, &QAction::triggered, this, [this, id = entry.id] { emit sessionChosen(id); });
    }
    mMenu->addSeparator();
    connect(mMenu->addAction(tr("Clear Recent Sessions")), &QAction::triggered, this, [this] {
        mStore->ClearRecent();
    });
}

void RecentSessionsMenu::AddNote(const QString &text)
{
    mMenu->addAction(text)->setEnabled(false);
}
