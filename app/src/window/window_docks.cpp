#include "window/window_docks.hpp"

#include "docks/anchors_dock.hpp"
#include "docks/histogram_dock.hpp"
#include "docks/parse_errors_dock.hpp"
#include "docks/record_detail_dock.hpp"
#include "docks/session_bind_context.hpp"
#include "models/histogram_model.hpp"
#include "session/log_session.hpp"
#include "settings/app_settings.hpp"
#include "settings/remembered_state.hpp"
#include "views/log_session_view.hpp"
#include "window/filter_controller.hpp"
#include "window/pane_navigator.hpp"
#include "window/record_details.hpp"

#include <QAction>
#include <QApplication>
#include <QDockWidget>
#include <QEvent>
#include <QKeySequence>
#include <QMainWindow>
#include <QMenu>
#include <QSignalBlocker>

#include <algorithm>
#include <cstddef>

namespace
{

/** Shows a dock and brings it to the front of the docks that share its place. */
void Reveal(QDockWidget *dock)
{
    dock->show();
    dock->raise();
}

} // namespace

WindowDocks::WindowDocks(
    QAction *showRecordDetails,
    FilterController *filters,
    AppSettings &settings,
    RememberedState &remembered,
    const ThemeControl &theme,
    QMainWindow *window
)
    : QObject(window), mWindow(window), mRemembered(remembered), mTheme(&theme), mToggleRecordDetails(showRecordDetails)
{
    CreateAnchors();
    CreateHistogram(filters, settings);
    CreateParseErrors();
    CreateRecordDetails(filters);
    CreateOverviewRailToggle(settings);
}

QAction *WindowDocks::CreateToggle(const QString &text, const QString &objectName, const QKeySequence &shortcut)
{
    auto *const action = new QAction(text, mWindow);
    action->setObjectName(objectName);
    action->setCheckable(true);
    action->setShortcut(shortcut);
    mWindow->addAction(action);
    return action;
}

template <class Dock> void WindowDocks::Connect(Dock *dock, QAction *toggle, void (Dock::*closed)())
{
    dock->installEventFilter(this);
    connect(toggle, &QAction::toggled, this, [dock](bool on) {
        if (on)
        {
            Reveal(dock);
            // The user asked for the panel, in contrast to one that opens on its own.
            PaneNavigator::Focus(dock);
        }
        else
        {
            // Hiding the dock would not run its closeEvent, which sends the signal below.
            dock->close();
        }
    });
    // A dock also becomes invisible when another one covers it, so only the closed signal removes the check mark.
    connect(dock, &QDockWidget::visibilityChanged, this, [toggle](bool visible) {
        if (visible)
        {
            const QSignalBlocker blocker(toggle);
            toggle->setChecked(true);
        }
    });
    connect(dock, &QDockWidget::visibilityChanged, this, [this, dock](bool visible) {
        if (visible)
        {
            ChooseWidth(dock);
        }
    });
    // A panel that the user drags to another side has a width already.
    connect(dock, &QDockWidget::dockLocationChanged, this, [this, dock] {
        if (dock->isVisible())
        {
            mSidesWithWidth |= SideOf(dock);
        }
    });
    connect(dock, closed, this, [toggle] {
        const QSignalBlocker blocker(toggle);
        toggle->setChecked(false);
    });
    dock->hide();
}

void WindowDocks::CreateParseErrors()
{
    mParseErrors = new ParseErrorsDock(mWindow);
    mWindow->addDockWidget(Qt::BottomDockWidgetArea, mParseErrors);
    mToggleParseErrors = CreateToggle(tr("&Parse Errors"), QStringLiteral("actionToggleParseErrors"), {});
    mToggleParseErrors->setToolTip(tr("Show or hide the Parse Errors panel."));
    Connect(mParseErrors, mToggleParseErrors, &ParseErrorsDock::closed);

    connect(
        mParseErrors,
        &ParseErrorsDock::errorActivated,
        this,
        [this](const QString &source, quint64 firstLine, quint64 lastLine) {
            if (!mView.isNull())
            {
                mView->GotoParseErrorLines(source, firstLine, lastLine);
            }
        }
    );
    connect(mParseErrors, &ParseErrorsDock::firstBatchArrived, this, &WindowDocks::OfferParseErrors);
}

void WindowDocks::CreateRecordDetails(FilterController *filters)
{
    mRecordDetails = new RecordDetailDock(mRemembered, mWindow);
    mWindow->addDockWidget(Qt::RightDockWidgetArea, mRecordDetails);
    mDetails = new RecordDetails(mRecordDetails, filters, *mTheme, mRemembered, mWindow);
    // The shortcut works only after the action was added to a widget, and the View menu is empty until it is opened.
    mWindow->addAction(mToggleRecordDetails);
    Connect(mRecordDetails, mToggleRecordDetails, &RecordDetailDock::closed);
    // The dock is not updated while nobody can see it.
    connect(mRecordDetails, &QDockWidget::visibilityChanged, mDetails, [this](bool visible) {
        if (visible)
        {
            mDetails->FollowSelection();
        }
    });
}

void WindowDocks::CreateAnchors()
{
    mAnchors = new AnchorsDock(*mTheme, mWindow);
    mWindow->addDockWidget(Qt::RightDockWidgetArea, mAnchors);
    mToggleAnchors =
        CreateToggle(tr("&Anchors"), QStringLiteral("actionToggleAnchors"), QKeySequence(Qt::CTRL | Qt::Key_K));
    Connect(mAnchors, mToggleAnchors, &AnchorsDock::closed);
    connect(mAnchors, &AnchorsDock::jumpToAnchorRequested, this, &WindowDocks::SelectRow);
}

void WindowDocks::CreateHistogram(FilterController *filters, AppSettings &settings)
{
    mHistogram = new HistogramDock(*mTheme, mWindow);
    mWindow->addDockWidget(Qt::BottomDockWidgetArea, mHistogram);
    mToggleHistogram =
        CreateToggle(tr("&Histogram"), QStringLiteral("actionToggleHistogram"), QKeySequence(Qt::CTRL | Qt::Key_H));
    Connect(mHistogram, mToggleHistogram, &HistogramDock::closed);

    HistogramModel *const histogram = mHistogram->Model();
    histogram->SetCountsOnlyShownRows(settings.HistogramCountsOnlyShownRows());
    connect(
        histogram, &HistogramModel::countsOnlyShownRowsChanged, &settings, &AppSettings::SetHistogramCountsOnlyShownRows
    );
    connect(
        &settings, &AppSettings::histogramCountsOnlyShownRowsChanged, histogram, &HistogramModel::SetCountsOnlyShownRows
    );

    connect(mHistogram, &HistogramDock::bucketClicked, this, [this](std::size_t bucket) {
        if (const int row = mHistogram->Model()->FirstRowInBucket(bucket); row >= 0)
        {
            SelectRow(row);
        }
        else if (!mSession.isNull())
        {
            // A live tail can drop the rows of a bucket before the histogram is counted again.
            mSession->ShowStatus(tr("No visible row in the selected bucket."));
        }
    });
    // An anchor need not be on the first row of its bucket.
    connect(mHistogram, &HistogramDock::anchorClicked, this, &WindowDocks::SelectRow);
    connect(mHistogram, &HistogramDock::timeRangeSelected, this, [this, filters](qint64 from, qint64 to) {
        if (const HistogramModel *const model = mHistogram->Model(); model->HasTimeColumn())
        {
            filters->ShowTimeRange(model->TimeColumnIndex(), from, to);
        }
    });
}

void WindowDocks::CreateOverviewRailToggle(AppSettings &settings)
{
    mToggleOverviewRail = CreateToggle(
        tr("&Overview Rail"), QStringLiteral("actionToggleOverviewRail"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R)
    );
    mToggleOverviewRail->setChecked(settings.ShowOverviewRail());
    connect(mToggleOverviewRail, &QAction::toggled, &settings, &AppSettings::SetShowOverviewRail);
    connect(&settings, &AppSettings::showOverviewRailChanged, mToggleOverviewRail, &QAction::setChecked);
}

void WindowDocks::Bind(LogSession *session, LogSessionView *view)
{
    mSession = session;
    mView = view;
    mDetails->Bind(session, view);
    const SessionBindContext context = SessionBindContext::FromSessionAndView(session, view);
    mParseErrors->Bind(context);
    mHistogram->Bind(context);
    mRecordDetails->Bind(context);
    mAnchors->Bind(context);
}

QList<QDockWidget *> WindowDocks::Panels() const
{
    return {mRecordDetails, mAnchors, mParseErrors, mHistogram};
}

bool WindowDocks::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Close && !mView.isNull())
    {
        const auto *const dock = qobject_cast<QDockWidget *>(watched);
        const QWidget *const focused = QApplication::focusWidget();
        // Hiding the dock would move the focus to some other widget.
        if (dock != nullptr && (dock == focused || dock->isAncestorOf(focused)))
        {
            PaneNavigator::Focus(mView);
        }
    }
    return QObject::eventFilter(watched, event);
}

void WindowDocks::ArrangeByDefault()
{
    mWindow->tabifyDockWidget(mAnchors, mRecordDetails);
    mWindow->tabifyDockWidget(mHistogram, mParseErrors);
}

Qt::DockWidgetArea WindowDocks::SideOf(QDockWidget *dock) const
{
    const Qt::DockWidgetArea area = dock->isFloating() ? Qt::NoDockWidgetArea : mWindow->dockWidgetArea(dock);
    return area == Qt::LeftDockWidgetArea || area == Qt::RightDockWidgetArea ? area : Qt::NoDockWidgetArea;
}

void WindowDocks::KeepRestoredWidths()
{
    mSidesWithWidth = mRemembered.SidesWithWidth();
    for (QDockWidget *const dock : Panels())
    {
        if (!dock->isHidden())
        {
            mSidesWithWidth |= SideOf(dock);
        }
    }
}

void WindowDocks::ChooseWidth(QDockWidget *dock)
{
    const Qt::DockWidgetArea side = SideOf(dock);
    if (side == Qt::NoDockWidgetArea || mSidesWithWidth.testFlag(side))
    {
        return;
    }
    mSidesWithWidth |= side;
    mRemembered.RememberSideWithWidth(side);
    constexpr int WINDOW_SHARE = 4;
    const int width = std::max(mWindow->width() / WINDOW_SHARE, dock->minimumSizeHint().width());
    mWindow->resizeDocks({dock}, {width}, Qt::Horizontal);
}

void WindowDocks::AppendToggles(QMenu *menu) const
{
    menu->addActions({mToggleAnchors, mToggleRecordDetails, mToggleHistogram, mToggleOverviewRail, mToggleParseErrors});
}

void WindowDocks::ShowParseErrors(
    LogSession *session, const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source
)
{
    mParseErrors->AppendParseErrorsForSession(session, title, errors, source);
    if (session != mSession)
    {
        session->QueueParseErrorsRaise();
    }
}

void WindowDocks::ForgetParseErrors(const LogSession *session)
{
    if (session == mSession)
    {
        mParseErrors->ResetSessionState();
    }
}

void WindowDocks::ShowRecordDetails(const QModelIndex &row)
{
    mDetails->ShowRow(row);
}

void WindowDocks::RevealParseErrors()
{
    Reveal(mParseErrors);
}

void WindowDocks::OfferParseErrors()
{
    const bool wasHidden = mParseErrors->isHidden();
    mParseErrors->show();
    if (!mHistogram->isHidden() && mWindow->tabifiedDockWidgets(mHistogram).contains(mParseErrors))
    {
        // Only the tab appears, so that the chart stays in view. A panel that was open before stays where it is.
        if (wasHidden)
        {
            mHistogram->raise();
        }
        return;
    }
    mParseErrors->raise();
}

void WindowDocks::SelectRow(int sourceRow)
{
    if (!mView.isNull())
    {
        mView->SelectSourceRow(sourceRow);
    }
}
