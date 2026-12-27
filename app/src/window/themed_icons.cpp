#include "window/themed_icons.hpp"

#include "theme/icon_loader.hpp"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDockWidget>
#include <QEvent>
#include <QIcon>
#include <QMainWindow>
#include <QPalette>
#include <QPixmap>

#include <utility>

namespace
{

/** Paints the icon of an action for every state in which a button can show it. */
QIcon MakeActionIcon(const QString &path, const QString &checkedPath, const QWidget *anchor)
{
    const icon_loader::IconRenderParams params = icon_loader::ResolveAnchorIconParams(anchor);
    QIcon icon = icon_loader::MakeThemedIcon(path, params.tint, params.sizePx, params.devicePixelRatio);
    if (icon.isNull())
    {
        return icon;
    }
    const auto add = [&](const QString &drawing, const QColor &tint, QIcon::Mode mode, QIcon::State state) {
        const QPixmap pixmap = icon_loader::MakeThemedPixmap(drawing, tint, params.sizePx, params.devicePixelRatio);
        if (!pixmap.isNull())
        {
            icon.addPixmap(pixmap, mode, state);
        }
    };
    if (!checkedPath.isEmpty())
    {
        add(checkedPath, params.tint, QIcon::Normal, QIcon::On);
    }
    // The style makes the disabled icon from the normal one. For a light drawing it is almost as bright, so a disabled
    // action would look enabled in a dark theme.
    const QColor disabledTint = anchor->palette().color(QPalette::Disabled, QPalette::WindowText);
    add(path, disabledTint, QIcon::Disabled, QIcon::Off);
    add(checkedPath.isEmpty() ? path : checkedPath, disabledTint, QIcon::Disabled, QIcon::On);
    return icon;
}

} // namespace

ThemedIcons::ThemedIcons(QMainWindow *window)
    : QObject(window), mWindow(window)
{
}

void ThemedIcons::Add(QAction *action, QWidget *anchor, const QString &path, const QString &checkedPath)
{
    mEntries.push_back({.action = action, .anchor = anchor, .path = path, .checkedPath = checkedPath});
    if (anchor != mWindow)
    {
        // Qt installs a filter only once, also if an anchor has many actions.
        anchor->installEventFilter(this);
    }
}

void ThemedIcons::FollowDocks()
{
    // Qt puts its own icons back when a dock is floated or docked.
    const auto docks = mWindow->findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly);
    for (const QDockWidget *dock : docks)
    {
        connect(dock, &QDockWidget::topLevelChanged, this, &ThemedIcons::RefreshDockButtons, Qt::QueuedConnection);
    }
}

void ThemedIcons::Refresh()
{
    for (const Entry &entry : std::as_const(mEntries))
    {
        if (entry.action.isNull())
        {
            continue;
        }
        const QWidget *anchor = entry.anchor.isNull() ? mWindow : entry.anchor.data();
        entry.action->setIcon(MakeActionIcon(entry.path, entry.checkedPath, anchor));
    }
    RefreshDockButtons();
}

bool ThemedIcons::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::PaletteChange)
    {
        Refresh();
    }
    return QObject::eventFilter(watched, event);
}

void ThemedIcons::RefreshDockButtons()
{
    // About the size of the drawings of the style.
    constexpr int ICON_SIZE_PX = 12;
    // A dock can still have the old palette while the theme changes, so take the one of the application.
    const QColor tint = QApplication::palette().color(QPalette::Active, QPalette::WindowText);
    const auto docks = mWindow->findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly);
    for (const QDockWidget *dock : docks)
    {
        const auto setIcon = [&](const QString &buttonName, const QString &path) {
            auto *button = dock->findChild<QAbstractButton *>(buttonName, Qt::FindDirectChildrenOnly);
            if (button != nullptr)
            {
                button->setIcon(icon_loader::MakeThemedIcon(path, tint, ICON_SIZE_PX, dock->devicePixelRatioF()));
            }
        };
        setIcon(QStringLiteral("qt_dockwidget_closebutton"), QStringLiteral(":/icons/x.svg"));
        setIcon(QStringLiteral("qt_dockwidget_floatbutton"), QStringLiteral(":/icons/copy.svg"));
    }
}
