/**
 * @brief What the panels of a window need from the tab that they show.
 *
 * WindowDocks makes a context from the session and view of the selected tab and passes it to every panel. A default one
 * stands for no tab.
 */
#pragma once

#include <QPointer>

class QItemSelectionModel;

namespace logapp
{

class LogSession;
class LogSessionView;
class LogModel;
class LogFilterModel;
class RowOrderProxyModel;
class AnchorManager;
class HighlightRuleSet;

/**
 * @brief The objects of a session and its view. The context owns none of them.
 *
 * Each pointer becomes null when its object is destroyed.
 */
struct SessionBindContext
{
    /**
     * @brief Returns the context of a session and its view, or an unbound one if either is null.
     *
     * The selection model stays null while the view has no table.
     */
    [[nodiscard]] static SessionBindContext FromSessionAndView(LogSession *session, LogSessionView *view);

    /** @brief Returns a context with no objects. */
    [[nodiscard]] static SessionBindContext MakeUnbound() noexcept
    {
        return SessionBindContext{};
    }

    /** @brief The session. */
    QPointer<LogSession> session;
    /** @brief The view that shows the session. */
    QPointer<LogSessionView> view;

    /** @brief The rows of the session, in the order in which they arrived. */
    QPointer<LogModel> model;
    /** @brief The proxy that can put the newest rows first. */
    QPointer<RowOrderProxyModel> rowOrderProxy;
    /** @brief The proxy that filters and sorts. */
    QPointer<LogFilterModel> filterProxy;

    /** @brief The anchors of the session. */
    QPointer<AnchorManager> anchors;
    /** @brief The highlight rules of the session. */
    QPointer<HighlightRuleSet> highlights;

    /** @brief The selection of the table of the view. */
    QPointer<QItemSelectionModel> selection;

    /** @brief Whether every object except the selection model is there. */
    [[nodiscard]] bool IsBound() const noexcept
    {
        return !session.isNull() && !view.isNull() && !model.isNull() && !rowOrderProxy.isNull() &&
               !filterProxy.isNull() && !anchors.isNull() && !highlights.isNull();
    }
};

} // namespace logapp
