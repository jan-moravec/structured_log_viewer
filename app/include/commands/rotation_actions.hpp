/**
 * @brief The two actions about rotated logs in the Settings menu.
 *
 * A log that was rotated continues in older files next to it. One action chooses whether they are opened together with
 * the log, and the other one closes them again for the selected tab.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <QObject>
#include <QPointer>

class QAction;

namespace logapp
{

class AppSettings;
class LogSession;
class SessionArchive;

/** @brief Keeps the actions in line with the selected tab. */
class RotationActions : public QObject
{
    Q_OBJECT

public:
    /** @brief The actions must exist as long as this object. */
    RotationActions(
        QAction *addHistory, QAction *undo, AppSettings &settings, SessionArchive *archive, QObject *parent
    );

    void Bind(LogSession *session);

private:
    void Refresh();
    void SetAddHistory(bool add);

    /** @brief Opens only the file that the user asked for. The session is saved first, because its rows change. */
    void Undo();

    QAction *mAddHistory;
    QAction *mUndo;
    AppSettings *mSettings;
    SessionArchive *mArchive;
    QPointer<LogSession> mSession;
    ScopedConnections mConnections;
};

} // namespace logapp
