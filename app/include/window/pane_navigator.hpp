/**
 * @brief Moves the focus between the parts of a window with F6 and Shift+F6.
 *
 * Tab goes from one control to the next, which is a long way in a window with panels. PaneNavigator goes from one part
 * to the next: the tabs, the find bar, the table, the panels and the toolbars. MainWindow creates one, and WindowDocks
 * uses it to focus a panel that was just opened.
 */
#pragma once

#include <QList>
#include <QObject>

class QAction;
class QDockWidget;
class QMenu;
class QToolBar;
class QWidget;

namespace logapp
{

class FindBar;
class SessionTabs;

/** @brief The actions that go to the next and to the previous part of a window. */
class PaneNavigator : public QObject
{
    Q_OBJECT

public:
    /** @brief The parts of a window next to its tabs, in the order in which they are visited. */
    struct Panes
    {
        QList<QDockWidget *> panels;
        QList<QToolBar *> toolbars;
    };

    /** @brief Creates the actions and adds them to the window. The parts must live as long as the window. */
    PaneNavigator(SessionTabs *tabs, FindBar *bar, Panes panes, QWidget *window);

    void AppendActions(QMenu *menu) const;

    /** @brief Goes to the next part that can be seen, or to the previous one. After the last one comes the first. */
    void Move(bool forward);

    /**
     * @brief Gives the focus to the most useful widget of a part.
     *
     * This is its focus proxy, the part itself, or the first widget in it that can have the focus. A panel gets the
     * focus even if it has no such widget, so that its shortcuts work.
     *
     * @return False if nothing in it can have the focus.
     */
    static bool Focus(QWidget *pane);

private:
    /** @brief The parts in their order. The table is the one of the selected tab. */
    [[nodiscard]] QList<QWidget *> AllPanes() const;

    SessionTabs *mTabs;
    FindBar *mFindBar;
    Panes mPanes;
    QAction *mNext;
    QAction *mPrevious;
};

} // namespace logapp
