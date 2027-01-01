/**
 * @brief The pause between an edit of the highlight rules and matching the rows against them.
 *
 * Matching every row again takes long in a large log, and the user may still be typing. So HighlightDelay gives the
 * rules of a view to the HighlightRuleSet only after a pause, which is longer if matching took long the last time.
 *
 * LogSession owns one for its view.
 */
#pragma once

#include <loglib/config/session_view.hpp>

#include <QObject>
#include <QTimer>

#include <chrono>

namespace logapp
{

class HighlightRuleSet;
class LogModel;

/** @brief Gives the highlight rules of one view to a HighlightRuleSet, at once or after a pause. */
class HighlightDelay : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief Matches the rows of a model against the rules of a view.
     *
     * @param view Holds the rules. It must outlive this.
     */
    HighlightDelay(LogModel &model, HighlightRuleSet &highlights, const loglib::SessionView &view, QObject *parent);

    /** @brief Matches after a pause, and starts the pause again if it already runs. */
    void ApplyLater();

    /** @brief Matches now if a pause runs. */
    void ApplyPending();

    /** @brief Matches now, and ends the pause. */
    void Apply();

private:
    /** @brief The shortest pause. */
    static constexpr std::chrono::milliseconds PAUSE{300};

    LogModel &mModel;
    HighlightRuleSet &mHighlights;
    const loglib::SessionView &mView;
    QTimer mTimer;
    // How long matching took the last time. A large log gets a longer pause, so that typing stays smooth.
    std::chrono::milliseconds mDuration{0};
};

} // namespace logapp
