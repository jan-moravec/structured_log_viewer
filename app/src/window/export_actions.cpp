#include "window/export_actions.hpp"

#include "dialogs/export_dialog.hpp"
#include "dialogs/session_bundle_dialog.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "session/session_loader.hpp"
#include "settings/remembered_state.hpp"
#include "support/user_prompts.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/output/exports/row_exporter.hpp>
#include <loglib/output/session_bundle.hpp>
#include <loglib/table/log_table.hpp>

#include <QDateTime>
#include <QDialog>
#include <QFileInfo>
#include <QItemSelectionModel>
#include <QLatin1String>
#include <QWidget>

#include <cstddef>
#include <numeric>
#include <utility>
#include <vector>

namespace
{

/** Returns the name of the first log without its extension, or an empty text if the tab does not show a file. */
QString NameOfLog(const LogSession &session)
{
    const auto &source = session.CurrentSource();
    if (!source.has_value() || source->locators.empty())
    {
        return {};
    }
    QString name = QFileInfo(QString::fromStdString(source->locators.front().path)).completeBaseName();
    // The name of a bundle can have the extension twice, and an export would add it once more.
    const QLatin1String extension(loglib::SESSION_BUNDLE_EXTENSION);
    if (name.endsWith(extension, Qt::CaseInsensitive))
    {
        name.chop(extension.size());
    }
    return name;
}

} // namespace

ExportActions::ExportActions(UserPrompts &prompts, QWidget *window)
    : QObject(window), mPrompts(prompts), mWindow(window)
{
}

void ExportActions::Bind(LogSession *session, LogSessionView *view)
{
    mSession = session;
    mView = view;
}

void ExportActions::Refuse(const QString &title, const QString &reason)
{
    mPrompts.Show(mWindow, UserPrompts::Severity::Information, title, reason);
}

void ExportActions::ExportRows()
{
    // The shortcut can be pressed again before the progress of an export appears.
    if (mSession.isNull() || mView.isNull() || mSession->Exporter()->IsRunning())
    {
        return;
    }
    const QString title = tr("Export Filtered Rows");
    const LogModel *const model = mSession->Model();
    if (model->rowCount() == 0)
    {
        Refuse(title, tr("No rows are currently loaded."));
        return;
    }
    // The worker reads the table, so nothing may add rows to it. A paused live tail still does when it goes on.
    if (model->IsStreamingActive() || mSession->Loader()->IsOpeningFile())
    {
        Refuse(
            title,
            mSession->IsLiveTailSession() ? tr("Stop the live-tail session (Ctrl+Shift+X) before exporting.")
                                          : tr("Wait for the current file load to finish, then retry.")
        );
        return;
    }

    const QString name = NameOfLog(*mSession);
    const LogTableView *const table = mView->TableView();
    ExportDialog dialog(
        mPrompts,
        static_cast<std::size_t>(table->model()->rowCount()),
        static_cast<std::size_t>(table->selectionModel()->selectedRows().size()),
        name.isEmpty() ? QStringLiteral("export") : name,
        remembered::ExportFolder(),
        mSession->IsLiveTailSession(),
        mWindow
    );
    if (dialog.exec() != QDialog::Accepted || mView.isNull())
    {
        return;
    }
    const auto choice = dialog.Configuration();
    if (choice.destination.isEmpty())
    {
        return;
    }

    loglib::ExportRequest request;
    request.format = choice.format;
    request.rows = mView->SourceRows(choice.selectionOnly);
    if (request.rows.empty())
    {
        Refuse(title, tr("No rows match the current selection."));
        return;
    }
    const loglib::ColumnLayout &layout = model->Layout();
    if (choice.includeHiddenColumns)
    {
        request.columns.resize(layout.Columns().size());
        std::iota(request.columns.begin(), request.columns.end(), std::size_t{0});
    }
    else
    {
        request.columns = loglib::VisibleColumnIndices(layout);
    }
    request.includeAllFieldsForJson = true;
    request.includeHeaderRow = choice.includeHeaderRow;
    mSession->Exporter()->ExportRows(std::move(request), choice.destination, ExportDialog::FormatLabel(choice.format));
}

void ExportActions::ExportBundle()
{
    if (mSession.isNull() || mSession->Exporter()->IsRunning())
    {
        return;
    }
    const QString title = tr("Export Session Bundle");
    const LogModel *const model = mSession->Model();
    if (model->rowCount() == 0)
    {
        Refuse(title, tr("No rows are currently loaded."));
        return;
    }
    const bool isFollowing = model->IsStreamingActive() && mSession->IsLiveTailSession();
    if (mSession->Loader()->IsOpeningFile() || (model->IsStreamingActive() && !isFollowing))
    {
        Refuse(title, tr("Wait for the current file load to finish, then retry."));
        return;
    }
    if (isFollowing)
    {
        const UserPrompts::Answer answer = mPrompts.Ask(
            mWindow,
            {
                .title = title,
                .text =
                    tr("Exporting a bundle will stop the live-tail session. Existing rows are captured "
                       "in the bundle, but new lines from the tailed source are not preserved. Continue?"),
                .accept = tr("Export"),
                .acceptIsDefault = true,
            }
        );
        if (answer != UserPrompts::Answer::Accept || mSession.isNull())
        {
            return;
        }
        // The bundle must not change while it is written.
        mSession->StopStreaming();
    }

    QString name = NameOfLog(*mSession);
    if (name.isEmpty())
    {
        name =
            QStringLiteral("session-%1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss")));
    }
    SessionBundleDialog dialog(
        mPrompts,
        model->Table().Data().Lines().size(),
        name,
        remembered::ExportFolder(),
        mSession->IsLiveTailSession(),
        mWindow
    );
    if (dialog.exec() != QDialog::Accepted || mSession.isNull())
    {
        return;
    }
    const auto choice = dialog.Configuration();
    if (!choice.destination.isEmpty())
    {
        mSession->Exporter()->ExportBundle(choice.destination, choice.compressionLevel, choice.totalWorkers);
    }
}
