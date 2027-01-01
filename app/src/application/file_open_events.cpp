#include "application/file_open_events.hpp"

#include "support/uuid_utils.hpp"

#include <QEvent>
#include <QFileOpenEvent>
#include <QString>

#include <utility>

namespace logapp
{

QStringList FileOpenEvents::Take()
{
    return std::exchange(mFiles, {});
}

bool FileOpenEvents::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() != QEvent::FileOpen)
    {
        return QObject::eventFilter(watched, event);
    }
    // Qt sends this type only with this class.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast)
    if (const QString file = static_cast<const QFileOpenEvent *>(event)->file(); !file.isEmpty())
    {
        mFiles.append(CanonicalDisplayPath(file));
        emit arrived();
    }
    return true;
}

} // namespace logapp
