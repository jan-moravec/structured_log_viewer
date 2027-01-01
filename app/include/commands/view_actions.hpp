/**
 * @brief The zoom and the row height of the log tables, and the full screen mode of a window.
 *
 * ViewActions handles these entries of the View menu. The zoom and the row height are preferences, so they change the
 * tables of all tabs and windows and are kept for the next start. ThemeControl works out the font from the zoom, and
 * each table its row height.
 */
#pragma once

#include <QObject>

class QAction;
class QEvent;
class QWidget;

namespace logapp
{

class AppSettings;

/** @brief Handles the zoom, row height and full screen actions of one window. */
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
        QAction *compactRows = nullptr;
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

} // namespace logapp
