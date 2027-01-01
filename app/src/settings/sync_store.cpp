#include "settings/sync_store.hpp"

#include <QSettings>
#include <QtGlobal>

namespace logapp
{

QSettings &SyncStore(QSettings &store)
{
#ifdef Q_OS_WIN
    // All instances see the same registry at any time. A sync would only wait until all of it is on the disk.
    if (store.format() == QSettings::NativeFormat)
    {
        return store;
    }
#endif
    store.sync();
    return store;
}

} // namespace logapp
