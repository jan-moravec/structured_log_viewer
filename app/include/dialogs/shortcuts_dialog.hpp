/**
 * @brief The window that lists the keyboard shortcuts.
 *
 * MainWindow opens it from the Help menu. It reads the shortcuts from the actions of that window.
 */
#pragma once

#include <QDialog>

QT_BEGIN_NAMESPACE
class QMainWindow;
class QTextBrowser;
QT_END_NAMESPACE

namespace logapp
{

/** @brief Lists every shortcut of a main window. The list is made again each time the window is shown. */
class ShortcutsDialog : public QDialog
{
    Q_OBJECT
public:
    /** @brief Creates the dialog for the actions of a main window, which is also its parent if none is given. */
    explicit ShortcutsDialog(QMainWindow *host, QWidget *parent = nullptr);

protected:
    void showEvent(QShowEvent *event) override;

private:
    /** @brief Fills the list from the actions of the window. */
    void RefreshContent();

    QMainWindow *mHost;
    QTextBrowser *mBrowser = nullptr;
};

} // namespace logapp
