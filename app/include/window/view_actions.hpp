/**
 * @brief The zoom of the log tables and the full screen mode of a window.
 *
 * ViewActions handles these entries of the View menu. The zoom is a preference, so it changes the tables of all tabs
 * and windows and is kept for the next start. ThemeControl works out the font from it.
 */
#pragma once

#include <QObject>

class AppSettings;
class QAction;
class QEvent;
class QWidget;

/** @brief Handles the zoom and full screen actions of one window. */
class ViewActions : public QObject
{
    Q_OBJECT

public:
    /** @brief The actions, which belong to the window. */
    struct Actions
    {
        QAction *zoomIn = nullptr;
        QAction *zoomOut = nullptr;
        QAction *resetZoom = nullptr;
        QAction *fullScreen = nullptr;
    };

    ViewActions(const Actions &actions, AppSettings &settings, QWidget *window);

    /** @brief Notices when the window enters or leaves the full screen mode, which the desktop can do too. */
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    /** @brief Goes to the next larger or smaller step. */
    void Zoom(bool larger);
    void ShowZoom(int percent) const;

    Actions mActions;
    AppSettings &mSettings;
    QWidget *mWindow;
};
