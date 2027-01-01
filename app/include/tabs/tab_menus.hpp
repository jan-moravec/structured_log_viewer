/**
 * @brief The right-click menus of the tabs of a window.
 *
 * TabMenus shows one menu for a tab and another one for the empty part of the tab strip. It copies the path of a log
 * and opens its folder itself. For everything that closes or clears a tab it sends a signal, because the window asks
 * about unsaved changes first.
 */
#pragma once

#include <QList>
#include <QObject>
#include <QString>

class QAction;
class QEvent;
class QMenu;
class QPoint;

namespace logapp
{

class LogSession;
class SessionTabs;

/** @brief Creates and shows the menus of the tab strip. */
class TabMenus : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief Adds the menus to the tabs, which become the parent.
     *
     * @param stripActions What the menu of the empty part of the strip offers.
     */
    TabMenus(SessionTabs *tabs, QList<QAction *> stripActions);

    /** @brief Creates the menu of a tab. The caller owns it. Returns null if there is no such tab. */
    [[nodiscard]] QMenu *CreateTabMenu(int index);

    /** @brief Shows the menu of the selected tab for the menu key, and the menu of the empty part of the strip. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    void clearRequested(LogSession *session);

    /** @brief The user wants to close these tabs, in this order. */
    void closeRequested(const QList<LogSession *> &sessions);

    void statusMessage(const QString &message);

private:
    /** @brief Shows a menu for a position in the strip. */
    void ShowMenuAt(const QPoint &position);

    /** @brief Adds the entries for the files of a tab. They are disabled if the log is not a file. */
    void AppendFileEntries(QMenu *menu, const LogSession *session);

    SessionTabs *mTabs;
    QList<QAction *> mStripActions;
};

} // namespace logapp
