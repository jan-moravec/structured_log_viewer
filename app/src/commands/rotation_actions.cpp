#include "commands/rotation_actions.hpp"

#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "support/disabled_reason.hpp"
#include "tabs/session_archive.hpp"

#include <QAction>

namespace logapp
{

RotationActions::RotationActions(
    QAction *addHistory, QAction *undo, AppSettings &settings, SessionArchive *archive, QObject *parent
)
    : QObject(parent), mAddHistory(addHistory), mUndo(undo), mSettings(&settings), mArchive(archive)
{
    // In contrast to toggled, this is not sent when Refresh changes the check mark.
    connect(mAddHistory, &QAction::triggered, this, &RotationActions::SetAddHistory);
    connect(mUndo, &QAction::triggered, this, &RotationActions::Undo);
}

void RotationActions::Bind(LogSession *session)
{
    mConnections.Clear();
    mSession = session;
    if (session == nullptr)
    {
        return;
    }
    mConnections += connect(session, &LogSession::presentationChanged, this, &RotationActions::Refresh);
    mConnections += connect(session->Loader(), &SessionLoader::loadingFinished, this, &RotationActions::Refresh);
    Refresh();
}

void RotationActions::Refresh()
{
    mAddHistory->setChecked(mSession->Loader()->FollowsRotatedFiles());
    SetDisabledReason(
        mUndo,
        mSession->Loader()->FilesBeforeRotation().isEmpty() ? tr("No rotated files were added to this tab.") : QString()
    );
}

void RotationActions::SetAddHistory(bool add)
{
    mSettings->SetAutoDetectRotatedHistory(add);
    // The sessions follow the preference. This source can also have another choice, which ends now.
    mSession->Loader()->ApplyRotationHistoryPreference(add);
}

void RotationActions::Undo()
{
    // A live tail goes on with the same file, so nothing of it is lost.
    if (mSession->Loader()->WasLiveTailBeforeRotation() || mArchive->PrepareClose(mSession))
    {
        mSession->Loader()->UndoRotatedFiles();
    }
}

} // namespace logapp
