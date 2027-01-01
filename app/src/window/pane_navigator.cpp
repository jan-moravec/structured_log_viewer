#include "window/pane_navigator.hpp"

#include "tabs/session_tabs.hpp"
#include "views/find_bar.hpp"
#include "views/log_session_view.hpp"

#include <QAction>
#include <QApplication>
#include <QDockWidget>
#include <QKeySequence>
#include <QMenu>
#include <QTabBar>
#include <QToolBar>
#include <QWidget>

#include <algorithm>
#include <iterator>
#include <utility>

namespace logapp
{

namespace
{

/** The widgets select their text or show a frame, as they do when the user comes with Tab. */
constexpr Qt::FocusReason REASON = Qt::ShortcutFocusReason;

bool CanHaveFocus(const QWidget *widget)
{
    return widget != nullptr && widget->isVisible() && widget->isEnabled() && widget->focusPolicy() != Qt::NoFocus;
}

/** Whether the user sees a part. A panel behind another one is visible for Qt, but no point of it is on the screen. */
bool IsOnScreen(const QWidget *pane)
{
    return pane->isVisible() && !pane->visibleRegion().isEmpty();
}

bool HoldsFocus(const QWidget *pane)
{
    const QWidget *const focused = QApplication::focusWidget();
    return pane == focused || pane->isAncestorOf(focused);
}

} // namespace

PaneNavigator::PaneNavigator(SessionTabs *tabs, FindBar *bar, Panes panes, QWidget *window)
    : QObject(window),
      mTabs(tabs),
      mFindBar(bar),
      mPanes(std::move(panes)),
      mNext(new QAction(tr("Ne&xt Pane"), this)),
      mPrevious(new QAction(tr("Previous Pan&e"), this))
{
    mNext->setObjectName(QStringLiteral("actionNextPane"));
    mNext->setShortcut(QKeySequence(Qt::Key_F6));
    mNext->setToolTip(tr("Go to the next part of the window: tabs, find bar, table, panels, toolbar."));
    mPrevious->setObjectName(QStringLiteral("actionPreviousPane"));
    mPrevious->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F6));
    mPrevious->setToolTip(tr("Go to the previous part of the window."));
    window->addActions({mNext, mPrevious});
    connect(mNext, &QAction::triggered, this, [this] { Move(true); });
    connect(mPrevious, &QAction::triggered, this, [this] { Move(false); });
}

void PaneNavigator::AppendActions(QMenu *menu) const
{
    menu->addActions({mNext, mPrevious});
}

QList<QWidget *> PaneNavigator::AllPanes() const
{
    QList<QWidget *> panes{mTabs->tabBar(), mFindBar, mTabs->ActiveView()};
    std::ranges::copy(mPanes.panels, std::back_inserter(panes));
    std::ranges::copy(mPanes.toolbars, std::back_inserter(panes));
    return panes;
}

void PaneNavigator::Move(bool forward)
{
    const QList<QWidget *> panes = AllPanes();
    const auto current = std::ranges::find_if(panes, HoldsFocus);
    if (current == panes.end())
    {
        Focus(mTabs->ActiveView());
        return;
    }
    const qsizetype count = panes.size();
    const qsizetype start = current - panes.begin();
    for (qsizetype step = 1; step < count; ++step)
    {
        QWidget *const pane = panes[(start + (forward ? step : count - step)) % count];
        if (IsOnScreen(pane) && Focus(pane))
        {
            return;
        }
    }
}

bool PaneNavigator::Focus(QWidget *pane)
{
    auto *const panel = qobject_cast<QDockWidget *>(pane);
    QWidget *const content = panel != nullptr ? panel->widget() : pane;
    QWidget *target = nullptr;
    if (CanHaveFocus(content->focusProxy()))
    {
        target = content->focusProxy();
    }
    else if (content->focusProxy() == nullptr && CanHaveFocus(content))
    {
        target = content;
    }
    else
    {
        const QList<QWidget *> children = content->findChildren<QWidget *>();
        const auto child = std::ranges::find_if(children, CanHaveFocus);
        target = child != children.end() ? *child : panel;
    }
    if (target == nullptr)
    {
        return false;
    }
    // A panel can float in a window of its own.
    target->activateWindow();
    target->setFocus(REASON);
    return true;
}

} // namespace logapp
