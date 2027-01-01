/**
 * @brief The entries of the Help menu that lead out of the program, and the About dialog.
 *
 * The documentation and the list of problems are pages of the project. HelpActions opens them in the browser of the
 * system. It sends nothing about the user or the open logs to them.
 */
#pragma once

#include <QObject>
#include <QString>

class QAction;
class QWidget;

namespace logapp
{

/** @brief Handles the actions of the Help menu of one window. */
class HelpActions : public QObject
{
    Q_OBJECT

public:
    /** @brief The actions, which belong to the window. */
    struct Actions
    {
        QAction *documentation = nullptr;
        QAction *reportProblem = nullptr;
        QAction *about = nullptr;
    };

    HelpActions(const Actions &actions, QWidget *window);

signals:
    /** @brief Reports that a page could not be opened. */
    void statusMessage(const QString &message);

private:
    /** @brief Makes an action open a page. Its tooltip shows the address. */
    void OpenOnClick(QAction *action, const QString &address);
    void ShowAbout();

    QWidget *mWindow;
};

} // namespace logapp
