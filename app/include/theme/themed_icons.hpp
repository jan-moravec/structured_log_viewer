/**
 * @brief Keeps the icons of a window readable in light and dark themes.
 *
 * The icons are line drawings that are painted in the text color, so they have to be painted again when the colors, the
 * style or the resolution of the screen change. ThemedIcons knows which drawing belongs to which action and also takes
 * care of the buttons in the title bars of the docks. MainToolbar, StreamControls and MainWindow register their actions
 * here.
 */
#pragma once

#include <QObject>
#include <QPointer>
#include <QString>

#include <vector>

class QAction;
class QMainWindow;
class QWidget;

namespace logapp
{

/** @brief The icons of the actions and docks of one window. */
class ThemedIcons : public QObject
{
    Q_OBJECT

public:
    /** @brief Creates an empty set for a window, which also becomes its parent. */
    explicit ThemedIcons(QMainWindow *window);

    /**
     * @brief Gives an action the drawing from a resource. The icon appears with the next Refresh.
     *
     * The anchor decides the size and the color of the icon. It is the toolbar that shows the action, or the window for
     * an action that is only in a menu. A checkable action can have another drawing for its checked state.
     */
    void Add(QAction *action, QWidget *anchor, const QString &path, const QString &checkedPath = {});

    /** @brief Keeps the icons in the title bars of the docks when a dock floats. Call it after all docks exist. */
    void FollowDocks();

    /** @brief Paints every icon again with the current colors. */
    void Refresh();

    /** @brief Paints the icons again when an anchor gets a new palette, which happens later than for the window. */
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    /** @brief An action with the widget whose colors and size it takes. */
    struct Entry
    {
        QPointer<QAction> action;
        QPointer<QWidget> anchor;
        QString path;
        QString checkedPath;
    };

    void RefreshDockButtons();

    QMainWindow *mWindow = nullptr;
    std::vector<Entry> mEntries;
};

} // namespace logapp
