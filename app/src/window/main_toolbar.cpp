#include "window/main_toolbar.hpp"

#include "theme/themed_icons.hpp"

#include <QAction>
#include <QMenu>
#include <QSizePolicy>
#include <QToolButton>

namespace logapp
{

MainToolbar::MainToolbar(const Actions &actions, ThemedIcons &icons, QWidget *parent)
    : QToolBar(tr("Main"), parent)
{
    setObjectName(QStringLiteral("mainToolbar"));
    setMovable(true);
    setAllowedAreas(Qt::AllToolBarAreas);
    setToolButtonStyle(Qt::ToolButtonIconOnly);
    // The size of the style can change with the theme.
    setIconSize({ICON_SIZE_PX, ICON_SIZE_PX});

    addAction(actions.open);
    QMenu *const streamMenu = AddMenuButton(
        actions.openLogStream, false, QStringLiteral("openStreamSplitButton"), QStringLiteral("openStreamSplitMenu")
    );
    streamMenu->addAction(actions.openLogStream);
    streamMenu->addAction(actions.openNetworkStream);

    addSeparator();
    QMenu *const addFilterMenu = AddMenuButton(
        actions.addFilter, false, QStringLiteral("addFilterSplitButton"), QStringLiteral("addFilterSplitMenu")
    );
    connect(addFilterMenu, &QMenu::aboutToShow, this, [this, addFilterMenu] {
        emit addFilterMenuOpening(addFilterMenu);
    });
    QMenu *const clearFiltersMenu = AddMenuButton(
        actions.clearFilters, false, QStringLiteral("clearFiltersSplitButton"), QStringLiteral("clearFiltersSplitMenu")
    );
    connect(clearFiltersMenu, &QMenu::aboutToShow, this, [this, clearFiltersMenu] {
        emit clearFiltersMenuOpening(clearFiltersMenu);
    });
    // There is no editor for sorting, so the whole button opens the menu.
    QMenu *const sortMenu =
        AddMenuButton(actions.sortBy, true, QStringLiteral("sortBySplitButton"), QStringLiteral("sortBySplitMenu"));
    connect(sortMenu, &QMenu::aboutToShow, this, [this, sortMenu] { emit sortMenuOpening(sortMenu); });
    addAction(actions.clearSort);

    addSeparator();
    addAction(actions.find);
    addAction(actions.recordDetails);
    addAction(actions.anchors);
    addAction(actions.histogram);
    addAction(actions.overviewRail);

    // Pushes the preferences to the other end.
    auto *spacer = new QWidget(this);
    spacer->setObjectName(QStringLiteral("mainToolbarSpacer"));
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    addWidget(spacer);
    addAction(actions.preferences);

    toggleViewAction()->setObjectName(QStringLiteral("actionToggleMainToolbar"));
    toggleViewAction()->setText(tr("Main &Toolbar"));

    AddIcons(actions, icons);
    LetTabReachButtons(this);
}

void MainToolbar::LetTabReachButtons(QToolBar *toolbar)
{
    for (QToolButton *const button : toolbar->findChildren<QToolButton *>())
    {
        button->setFocusPolicy(Qt::TabFocus);
    }
}

QMenu *MainToolbar::AddMenuButton(
    QAction *action, bool opensOnlyMenu, const QString &buttonName, const QString &menuName
)
{
    auto *button = new QToolButton(this);
    button->setObjectName(buttonName);
    button->setDefaultAction(action);
    button->setPopupMode(opensOnlyMenu ? QToolButton::InstantPopup : QToolButton::MenuButtonPopup);
    // A toolbar passes its look on to its own buttons only.
    button->setIconSize(iconSize());
    button->setToolButtonStyle(toolButtonStyle());
    auto *menu = new QMenu(button);
    menu->setObjectName(menuName);
    button->setMenu(menu);
    addWidget(button);
    return menu;
}

void MainToolbar::AddIcons(const Actions &actions, ThemedIcons &icons)
{
    icons.Add(actions.open, this, QStringLiteral(":/icons/folder-open.svg"));
    icons.Add(actions.openLogStream, this, QStringLiteral(":/icons/scroll-text.svg"));
    icons.Add(actions.openNetworkStream, this, QStringLiteral(":/icons/radio-tower.svg"));
    icons.Add(actions.addFilter, this, QStringLiteral(":/icons/funnel-plus.svg"));
    icons.Add(actions.clearFilters, this, QStringLiteral(":/icons/funnel-x.svg"));
    icons.Add(actions.sortBy, this, QStringLiteral(":/icons/arrow-down-up.svg"));
    icons.Add(actions.clearSort, this, QStringLiteral(":/icons/circle-x.svg"));
    icons.Add(actions.find, this, QStringLiteral(":/icons/search.svg"));
    icons.Add(actions.recordDetails, this, QStringLiteral(":/icons/panel-right-open.svg"));
    icons.Add(actions.anchors, this, QStringLiteral(":/icons/bookmark.svg"));
    icons.Add(actions.histogram, this, QStringLiteral(":/icons/bar-chart-3.svg"));
    icons.Add(actions.overviewRail, this, QStringLiteral(":/icons/minimap.svg"));
    icons.Add(actions.preferences, this, QStringLiteral(":/icons/settings-2.svg"));
}

} // namespace logapp
