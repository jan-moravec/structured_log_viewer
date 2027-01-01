#include "docks/histogram_dock.hpp"

#include "docks/session_bind_context.hpp"
#include "models/anchor_manager.hpp"
#include "models/histogram_model.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "views/histogram_widget.hpp"
#include "views/log_session_view.hpp"

#include <loglib/query/time_histogram.hpp>

#include <QCloseEvent>
#include <QShowEvent>
#include <QString>
#include <QVBoxLayout>
#include <QWidget>

#include <optional>

namespace logapp
{

HistogramDock::HistogramDock(const ThemeControl &theme, QWidget *parent)
    : QDockWidget(tr("Histogram"), parent)
{
    setObjectName(QStringLiteral("histogramDock"));
    setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);

    mModel = new HistogramModel(/*logModel=*/nullptr, /*anchors=*/nullptr, this);
    mWidget = new HistogramWidget(mModel, theme, this);
    setWidget(mWidget);

    connect(mModel, &HistogramModel::bucketSizeChosen, this, &HistogramDock::RememberBucketSize);
    connect(mWidget, &HistogramWidget::bucketClicked, this, &HistogramDock::bucketClicked);
    connect(mWidget, &HistogramWidget::anchorClicked, this, &HistogramDock::anchorClicked);
    connect(mWidget, &HistogramWidget::timeRangeSelected, this, &HistogramDock::timeRangeSelected);
}

void HistogramDock::Bind(const SessionBindContext &context)
{
    // The sources of a session stay the same objects, so a second bind to it has nothing to rebuild.
    LogSession *incoming = context.session.data();
    if (!mBoundSession.isNull() && mBoundSession.data() == incoming)
    {
        return;
    }

    // Until the new view is set, a change of the size is not a choice of the user.
    mView = nullptr;
    mModel->CancelPendingEmit();
    // Hidden binds subscribe immediately but defer the full walk.
    const bool deferRebuild = !isVisible();
    mModel->BindSources(context.model, context.filterProxy, context.anchors, deferRebuild);
    mDeferredRebuildOnShow = deferRebuild;

    // After the sources, which choose the size on their own, so that the size of the user wins.
    if (LogSessionView *const view = context.view.data(); view != nullptr)
    {
        if (const auto size = view->UiState().bucketSize; size.has_value())
        {
            mModel->SetBucketSize(*size);
        }
        mView = view;
    }
    mBoundSession = incoming;
}

void HistogramDock::Unbind()
{
    Bind(SessionBindContext::MakeUnbound());
}

LogSession *HistogramDock::BoundSession() const noexcept
{
    return mBoundSession.data();
}

void HistogramDock::RememberBucketSize()
{
    if (mView.isNull())
    {
        return;
    }
    mView->UiState().bucketSize =
        mModel->IsBucketSizePinned() ? std::optional(mModel->Index().BucketSize()) : std::nullopt;
}

void HistogramDock::closeEvent(QCloseEvent *event)
{
    // Mirror `AnchorsDock::closeEvent`: let the base class run first
    // so `closed()` fires only when the close actually goes through
    // (not on a vetoed close, which would leave the toggle out of
    // sync with a still-visible dock).
    QDockWidget::closeEvent(event);
    if (event->isAccepted())
    {
        emit closed();
    }
}

void HistogramDock::showEvent(QShowEvent *event)
{
    QDockWidget::showEvent(event);
    if (mDeferredRebuildOnShow)
    {
        mDeferredRebuildOnShow = false;
        // Include auto-sizing against rows accumulated while hidden.
        mModel->PumpDeferredBind();
    }
}

} // namespace logapp
