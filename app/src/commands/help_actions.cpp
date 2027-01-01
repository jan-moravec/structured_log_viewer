#include "commands/help_actions.hpp"

#include "dialogs/about_dialog.hpp"

#include <QAction>
#include <QDesktopServices>
#include <QUrl>
#include <QWidget>

namespace logapp
{

HelpActions::HelpActions(const Actions &actions, QWidget *window)
    : QObject(window), mWindow(window)
{
    const QString project = QStringLiteral("https://github.com/jan-moravec/structured_log_viewer");
    OpenOnClick(actions.documentation, project + QStringLiteral("/blob/main/doc/README.md"));
    OpenOnClick(actions.reportProblem, project + QStringLiteral("/issues/new"));
    connect(actions.about, &QAction::triggered, this, &HelpActions::ShowAbout);
}

void HelpActions::OpenOnClick(QAction *action, const QString &address)
{
    action->setToolTip(tr("Open %1 in the browser.").arg(address));
    connect(action, &QAction::triggered, this, [this, address] {
        if (!QDesktopServices::openUrl(QUrl(address)))
        {
            emit statusMessage(tr("Could not open the browser. The address is %1").arg(address));
        }
    });
}

void HelpActions::ShowAbout()
{
    auto *dialog = mWindow->findChild<AboutDialog *>();
    if (dialog == nullptr)
    {
        dialog = new AboutDialog(mWindow);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
    }
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

} // namespace logapp
