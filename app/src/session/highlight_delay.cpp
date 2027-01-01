#include "session/highlight_delay.hpp"

#include "models/highlight_rule_set.hpp"
#include "models/log_model.hpp"

#include <QElapsedTimer>

#include <algorithm>

namespace logapp
{

HighlightDelay::HighlightDelay(
    LogModel &model, HighlightRuleSet &highlights, const loglib::SessionView &view, QObject *parent
)
    : QObject(parent), mModel(model), mHighlights(highlights), mView(view)
{
    mTimer.setSingleShot(true);
    connect(&mTimer, &QTimer::timeout, this, &HighlightDelay::Apply);
}

void HighlightDelay::ApplyLater()
{
    mTimer.start(std::max(PAUSE, 3 * mDuration));
}

void HighlightDelay::ApplyPending()
{
    if (mTimer.isActive())
    {
        Apply();
    }
}

void HighlightDelay::Apply()
{
    mTimer.stop();
    QElapsedTimer duration;
    duration.start();
    mHighlights.SetRules(mView.highlightRules, mModel.Layout().Columns(), &mModel.Table());
    mDuration = std::chrono::milliseconds{duration.elapsed()};
}

} // namespace logapp
