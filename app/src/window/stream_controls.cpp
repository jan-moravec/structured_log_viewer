#include "window/stream_controls.hpp"

#include "models/log_model.hpp"
#include "models/qt_streaming_log_sink.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "support/disabled_reason.hpp"
#include "theme/themed_icons.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "window/main_toolbar.hpp"

#include <QAction>
#include <QMainWindow>
#include <QSignalBlocker>
#include <QToolBar>

#include <chrono>

namespace logapp
{

StreamControls::StreamControls(const Actions &actions, AppSettings &settings, ThemedIcons &icons, QMainWindow *window)
    : QObject(window), mActions(actions), mSettings(settings), mToolbar(window->addToolBar(tr("Stream Toolbar")))
{
    mToolbar->setObjectName(QStringLiteral("streamToolbar"));
    mToolbar->setMovable(true);
    mToolbar->setAllowedAreas(Qt::AllToolBarAreas);
    mToolbar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    mToolbar->setIconSize({MainToolbar::ICON_SIZE_PX, MainToolbar::ICON_SIZE_PX});
    mToolbar->addAction(actions.pause);
    mToolbar->addAction(actions.follow);
    mToolbar->addAction(actions.stop);
    MainToolbar::LetTabReachButtons(mToolbar);
    mToolbar->hide();

    mToolbarToggle = new QAction(tr("Stream Tool&bar"), this);
    mToolbarToggle->setObjectName(QStringLiteral("actionToggleStreamToolbar"));
    mToolbarToggle->setToolTip(tr("Show the buttons of a stream above the table while it runs."));
    mToolbarToggle->setCheckable(true);
    mToolbarToggle->setChecked(settings.ShowStreamToolbar());
    // The signal for a toggle would also come from a change that another window made.
    connect(mToolbarToggle, &QAction::triggered, this, [this](bool show) { mSettings.SetShowStreamToolbar(show); });
    connect(&settings, &AppSettings::showStreamToolbarChanged, this, [this](bool show) {
        mToolbarToggle->setChecked(show);
        Refresh();
    });

    // The button shows what a click does, so a paused stream has the icon for playing.
    icons.Add(actions.pause, mToolbar, QStringLiteral(":/icons/pause.svg"), QStringLiteral(":/icons/play.svg"));
    icons.Add(actions.follow, mToolbar, QStringLiteral(":/icons/arrow-down-to-line.svg"));
    icons.Add(actions.stop, mToolbar, QStringLiteral(":/icons/square-filled.svg"));

    mTicker.setInterval(std::chrono::seconds(1));
    connect(&mTicker, &QTimer::timeout, this, &StreamControls::ticked);

    connect(actions.pause, &QAction::toggled, this, [this](bool paused) {
        if (!mSession.isNull())
        {
            mSession->SetPaused(paused);
        }
    });
    connect(actions.stop, &QAction::triggered, this, [this] {
        if (!mSession.isNull())
        {
            mSession->StopStreaming();
        }
    });
    connect(actions.follow, &QAction::toggled, this, [this](bool follows) {
        if (!mSession.isNull() && !mView.isNull())
        {
            mView->SetFollowsNewest(follows);
            mView->TableView()->SetPendingNewRowsSuppressed(follows);
        }
    });
}

void StreamControls::Bind(LogSession *session, LogSessionView *view)
{
    mConnections.Clear();
    mSession = session;
    mView = view;
    Refresh();
    if (session == nullptr || view == nullptr)
    {
        return;
    }

    mConnections += connect(session, &LogSession::presentationChanged, this, &StreamControls::Refresh);
    mConnections += connect(session->Loader(), &SessionLoader::loadingFinished, this, &StreamControls::Refresh);
    mConnections += connect(session, &LogSession::displayOrderApplied, this, [this] {
        if (mSession->Model()->IsStreamingActive())
        {
            ScrollToNewestRowIfFollowing();
        }
    });
    mConnections +=
        connect(session->Model(), &LogModel::lineCountChanged, this, &StreamControls::ScrollToNewestRowIfFollowing);
    ConnectView();
    // Rows that arrived while the tab was hidden did not scroll its table.
    ScrollToNewestRowIfFollowing();
}

void StreamControls::ConnectView()
{
    const LogTableView *const table = mView->TableView();
    const auto stopFollowing = [this] { mActions.follow->setChecked(false); };
    mConnections += connect(mView, &LogSessionView::followTailDisengageRequested, this, stopFollowing);
    mConnections += connect(table, &LogTableView::userScrolledAwayFromTail, this, stopFollowing);

    const auto followLiveTail = [this] {
        if (mSession->Source().IsLive())
        {
            mActions.follow->setChecked(true);
        }
    };
    mConnections += connect(table, &LogTableView::userScrolledToTail, this, followLiveTail);
    mConnections += connect(table, &LogTableView::jumpToTailRequested, this, [this, followLiveTail] {
        mView->TableView()->AcknowledgePendingNewRows();
        mView->JumpToNewestRow();
        followLiveTail();
    });
}

void StreamControls::Refresh()
{
    if (mSession.isNull())
    {
        return;
    }
    // The mode of the session is set before the model starts to stream.
    const bool isLiveTail = mSession->Source().IsLive();
    mToolbar->setVisible(isLiveTail && mSettings.ShowStreamToolbar());
    // A click while nothing streams would set the state for the next stream.
    const QString noStream = isLiveTail ? QString() : tr("This tab has no running stream.");
    SetDisabledReason(mActions.follow, noStream);
    SetDisabledReason(mToolbarToggle, noStream);
    // The export needs the rows as they are, and has paused the stream itself.
    const bool isExporting = isLiveTail && mSession->Exporter()->IsRunning();
    const QString reason = isExporting ? tr("Wait until the export has finished.") : noStream;
    SetDisabledReason(mActions.pause, reason);
    SetDisabledReason(mActions.stop, reason);

    {
        const QtStreamingLogSink *sink = mSession->Model()->Sink();
        const QSignalBlocker blocker(mActions.pause);
        mActions.pause->setChecked(isLiveTail && sink != nullptr && sink->IsPausedByUser());
    }
    const bool follows = !mView.isNull() && mView->FollowsNewest();
    {
        const QSignalBlocker blocker(mActions.follow);
        mActions.follow->setChecked(follows);
    }
    if (!mView.isNull())
    {
        mView->TableView()->SetPendingNewRowsSuppressed(follows);
    }

    if (!isLiveTail)
    {
        mTicker.stop();
    }
    else if (!mTicker.isActive())
    {
        mTicker.start();
    }
}

void StreamControls::ScrollToNewestRowIfFollowing()
{
    // Rows can still arrive while the last tab closes, and then there is no view.
    if (!mSession.isNull() && !mView.isNull() && mSession->Source().IsLive() && mActions.follow->isChecked())
    {
        mView->JumpToNewestRow();
    }
}

} // namespace logapp
