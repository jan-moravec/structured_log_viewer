#include "session/recent_session_list.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSet>

namespace logapp
{

QList<RecentSession> OnePerLiveSource(const QList<RecentSession> &entries)
{
    QList<RecentSession> result;
    QSet<QString> seen;
    for (const RecentSession &entry : entries)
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

QString RecentSessionName(const RecentSession &entry)
{
    QString name = entry.label.isEmpty() ? entry.id : entry.label;
    if (entry.kind == RecentSession::Kind::Files)
    {
        return name;
    }
    const QString separator = QStringLiteral("://");
    const qsizetype scheme = entry.kind == RecentSession::Kind::NetworkStream ? name.indexOf(separator) : -1;
    const QString readable =
        scheme < 0 ? name
                   : QStringLiteral("%1 %2").arg(name.first(scheme).toUpper(), name.sliced(scheme + separator.size()));
    return QCoreApplication::translate("RecentSessions", "%1 (live)").arg(readable);
}

bool IsFileMissing(const RecentSession &entry)
{
    if (entry.kind == RecentSession::Kind::NetworkStream || entry.path.isEmpty())
    {
        return false;
    }
    const bool isOnOtherComputer = QDir::fromNativeSeparators(entry.path).startsWith(QStringLiteral("//"));
    return !isOnOtherComputer && !QFileInfo::exists(entry.path);
}

} // namespace logapp
