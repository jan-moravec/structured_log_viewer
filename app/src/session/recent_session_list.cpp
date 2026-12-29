#include "session/recent_session_list.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSet>

namespace logapp
{

QList<RecentSessionEntry> OnePerLiveSource(const QList<RecentSessionEntry> &entries)
{
    QList<RecentSessionEntry> result;
    QSet<QString> seen;
    for (const RecentSessionEntry &entry : entries)
    {
        if (!entry.liveKey.isEmpty() && seen.contains(entry.liveKey))
        {
            continue;
        }
        seen.insert(entry.liveKey);
        result.append(entry);
    }
    return result;
}

QString RecentSessionName(const RecentSessionEntry &entry)
{
    QString name = entry.label.isEmpty() ? entry.uuid : entry.label;
    if (entry.kind == RecentSessionEntry::Kind::Files)
    {
        return name;
    }
    const QString separator = QStringLiteral("://");
    const qsizetype scheme = entry.kind == RecentSessionEntry::Kind::NetworkStream ? name.indexOf(separator) : -1;
    const QString readable =
        scheme < 0 ? name
                   : QStringLiteral("%1 %2").arg(name.first(scheme).toUpper(), name.sliced(scheme + separator.size()));
    return QCoreApplication::translate("RecentSessions", "%1 (live)").arg(readable);
}

bool IsFileMissing(const RecentSessionEntry &entry)
{
    if (entry.kind == RecentSessionEntry::Kind::NetworkStream || entry.primaryLocator.isEmpty())
    {
        return false;
    }
    const bool isOnOtherComputer = QDir::fromNativeSeparators(entry.primaryLocator).startsWith(QStringLiteral("//"));
    return !isOnOtherComputer && !QFileInfo::exists(entry.primaryLocator);
}

} // namespace logapp
