/**
 * @brief The toolbar with the most used actions of a window.
 *
 * MainToolbar only arranges actions that MainWindow owns. The buttons for filters and sorting open a menu that depends
 * on the selected tab, so the toolbar emits a signal right before it shows such a menu, and the receiver fills it.
 */
#pragma once

#include <QToolBar>

class QAction;
class QMenu;

namespace logapp
{

class ThemedIcons;

/** @brief The main toolbar of one window. */
class MainToolbar : public QToolBar
{
    Q_OBJECT

public:
    /** @brief The actions on the toolbar, in the order of their buttons. All of them are needed. */
    struct Actions
    {
        QAction *open = nullptr;
        QAction *openLogStream = nullptr;
        QAction *openNetworkStream = nullptr;
        QAction *addFilter = nullptr;
        QAction *clearFilters = nullptr;
        QAction *sortBy = nullptr;
        QAction *clearSort = nullptr;
        QAction *find = nullptr;
        QAction *recordDetails = nullptr;
        QAction *anchors = nullptr;
        QAction *histogram = nullptr;
        QAction *overviewRail = nullptr;
        QAction *preferences = nullptr;
    };

    MainToolbar(const Actions &actions, ThemedIcons &icons, QWidget *parent);

    /** @brief The edge of an icon. The toolbar next to this one uses the same size, so that both look like one strip.
     */
    static constexpr int ICON_SIZE_PX = 20;

    /**
     * @brief Lets the keyboard reach the buttons of a toolbar, which Qt leaves out.
     *
     * A click still leaves the focus where it is. Call it after all actions were added.
     */
    static void LetTabReachButtons(QToolBar *toolbar);

signals:
    /** @brief Fill the menu with one entry for every column that can get a filter. */
    void addFilterMenuOpening(QMenu *menu);
    /** @brief Fill the menu with one entry for every filter that can be removed. */
    void clearFiltersMenuOpening(QMenu *menu);
    /** @brief Fill the menu with the columns to sort by. */
    void sortMenuOpening(QMenu *menu);

private:
    /** @brief Adds a button for an action that also has a menu, and returns the empty menu. */
    QMenu *AddMenuButton(QAction *action, bool opensOnlyMenu, const QString &buttonName, const QString &menuName);

    void AddIcons(const Actions &actions, ThemedIcons &icons);
};

} // namespace logapp
