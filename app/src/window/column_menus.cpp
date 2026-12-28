#include "window/column_menus.hpp"

#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_exporter.hpp"
#include "support/column_labels.hpp"
#include "support/column_type_mismatch.hpp"
#include "support/menu_text.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "window/disabled_reason.hpp"
#include "window/filter_controller.hpp"

#include <loglib/config/column_layout.hpp>

#include <QAction>
#include <QDialog>
#include <QHeaderView>
#include <QMenu>
#include <QPoint>
#include <QWidget>

#include <vector>

namespace
{

/** Closes a dialog that shows the columns of another tab. */
template <class Dialog> void CloseDialog(QPointer<Dialog> &dialog)
{
    if (dialog.isNull())
    {
        return;
    }
    // A change that is still on its way belongs to the tab that the dialog showed.
    QObject::disconnect(dialog, nullptr, nullptr, nullptr);
    dialog->hide();
    dialog->deleteLater();
    dialog.clear();
}

} // namespace

ColumnMenus::ColumnMenus(
    QMenu *sortMenu, QAction *clearSort, FilterController *filters, ThemeControl *theme, QWidget *window
)
    : QObject(window), mClearSort(clearSort), mFilters(filters), mTheme(theme), mWindow(window)
{
    logapp::SetDisabledReason(clearSort, tr("The rows are not sorted."));
    connect(clearSort, &QAction::triggered, this, [this] {
        if (!mView.isNull())
        {
            mView->TableView()->sortByColumn(-1, Qt::AscendingOrder);
        }
    });
    connect(sortMenu, &QMenu::aboutToShow, this, [this, sortMenu] {
        FillSortMenu(sortMenu);
        sortMenu->addSeparator();
        sortMenu->addAction(mClearSort);
    });
}

void ColumnMenus::Bind(LogSession *session, LogSessionView *view)
{
    mConnections.Clear();
    mSession = session;
    mView = view;
    CloseDialog(mManager);
    CloseDialog(mDiagnostics);
    if (session == nullptr || view == nullptr)
    {
        return;
    }

    const LogFilterModel *const rows = session->FilterProxy();
    const auto updateClearSort = [this, rows] {
        logapp::SetDisabledReason(mClearSort, rows->SortColumn() >= 0 ? QString() : tr("The rows are not sorted."));
    };
    mConnections += connect(rows, &QAbstractItemModel::layoutChanged, this, updateClearSort);
    mConnections += connect(rows, &QAbstractItemModel::modelReset, this, updateClearSort);
    updateClearSort();

    mConnections += connect(
        view->TableView()->horizontalHeader(), &QWidget::customContextMenuRequested, this, &ColumnMenus::ShowHeaderMenu
    );
}

template <class Action>
void ColumnMenus::OnTriggered(QAction *entry, const loglib::Column &column, const Action &action)
{
    connect(entry, &QAction::triggered, mView.data(), [session = mSession, keys = column.keys, action] {
        if (const int index = session->FindColumnIndexByKeys(keys); index >= 0)
        {
            action(index);
        }
    });
}

void ColumnMenus::AppendSortEntry(QMenu *menu, std::size_t column, Qt::SortOrder order, const QString &text)
{
    const LogModel *const model = mSession->Model();
    const LogFilterModel *const rows = mSession->FilterProxy();
    const int index = static_cast<int>(column);

    QAction *const entry = menu->addAction(text);
    entry->setCheckable(true);
    entry->setChecked(rows->SortColumn() == index && rows->SortOrder() == order);

    // Values of another type have no sensible order. A detected type has at most a few of them, and they come last.
    const bool mismatched = logapp::HasTypeMismatch(model->Layout().Columns()[column], model->ColumnHealth(index));
    QString reason;
    if (mismatched)
    {
        reason =
            tr("This column's data does not match its configured type, so sorting is disabled. "
               "Open Configuration Diagnostics to inspect or change the type.");
    }
    else if (model->rowCount() == 0)
    {
        reason = tr("There are no rows yet.");
    }
    logapp::SetDisabledReason(entry, reason);
    menu->setToolTipsVisible(true);
    OnTriggered(entry, model->Layout().Columns()[column], [view = mView, order](int current) {
        view->TableView()->sortByColumn(current, order);
    });
}

void ColumnMenus::FillSortMenu(QMenu *menu)
{
    menu->clear();
    qDeleteAll(menu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly));
    AppendSortMenus(menu);
}

void ColumnMenus::AppendSortMenus(QMenu *menu)
{
    if (mSession.isNull())
    {
        return;
    }
    if (const QString note = logapp::NoVisibleColumnNote(mSession->Model()->Layout().Columns()); !note.isEmpty())
    {
        menu->addAction(note)->setEnabled(false);
        return;
    }
    AppendSortMenu(menu, Qt::AscendingOrder, QStringLiteral("sortAscendingMenu"), tr("Sort &Ascending by"));
    AppendSortMenu(menu, Qt::DescendingOrder, QStringLiteral("sortDescendingMenu"), tr("Sort &Descending by"));
}

void ColumnMenus::AppendSortMenu(QMenu *menu, Qt::SortOrder order, const QString &name, const QString &text)
{
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
    const std::vector<QString> labels = logapp::ColumnLabels(columns);
    QMenu *const submenu = menu->addMenu(text);
    submenu->setObjectName(name);
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].visible)
        {
            AppendSortEntry(submenu, i, order, logapp::LiteralMenuText(labels[i]));
        }
    }
}

QMenu *ColumnMenus::CreateHeaderMenu(int column)
{
    if (mSession.isNull() || mView.isNull())
    {
        return nullptr;
    }
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
    if (column < 0 || static_cast<std::size_t>(column) >= columns.size())
    {
        return nullptr;
    }
    const auto index = static_cast<std::size_t>(column);
    const loglib::Column &clicked = columns[index];
    const QString name = logapp::LiteralMenuText(logapp::ColumnLabel(columns, index));

    auto *const menu = new QMenu(mView->TableView());
    if (clicked.visible)
    {
        OnTriggered(menu->addAction(tr("Hide \"%1\"").arg(name)), clicked, [view = mView](int current) {
            view->SetColumnVisible(current, false);
        });
    }
    QAction *const edit = menu->addAction(tr("Edit Column \"%1\"\u2026").arg(name));
    logapp::SetDisabledReason(edit, ReasonNotToEdit());
    OnTriggered(edit, clicked, [this](int current) { EditColumn(current); });
    mFilters->AppendColumnEntries(menu, column);
    if (clicked.visible)
    {
        menu->addSeparator();
        AppendSortEntry(menu, index, Qt::AscendingOrder, tr("Sort Ascending by \"%1\"").arg(name));
        AppendSortEntry(menu, index, Qt::DescendingOrder, tr("Sort Descending by \"%1\"").arg(name));
        menu->addAction(mClearSort);
    }
    return menu;
}

void ColumnMenus::ShowHeaderMenu(const QPoint &position)
{
    const QHeaderView *const header = mView->TableView()->horizontalHeader();
    if (QMenu *const menu = CreateHeaderMenu(header->logicalIndexAt(position)); menu != nullptr)
    {
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->popup(header->mapToGlobal(position));
    }
}

void ColumnMenus::ShowManager()
{
    if (mSession.isNull() || mView.isNull())
    {
        return;
    }
    if (mManager.isNull())
    {
        mManager = new ColumnsManagerDialog(mSession->Model(), mWindow);
        const ColumnsManagerDialog *const manager = mManager;
        const LogSessionView *const view = mView;
        connect(
            manager, &ColumnsManagerDialog::columnVisibilityChangeRequested, view, &LogSessionView::SetColumnVisible
        );
        connect(manager, &ColumnsManagerDialog::columnEditRequested, this, &ColumnMenus::EditColumn);
        if (mTheme != nullptr)
        {
            connect(mTheme, &ThemeControl::themeChanged, manager, &ColumnsManagerDialog::RefreshPalette);
        }
    }
    mManager->Refresh();
    mManager->show();
    mManager->raise();
    mManager->activateWindow();
}

void ColumnMenus::ShowDiagnostics()
{
    if (mSession.isNull())
    {
        return;
    }
    if (mDiagnostics.isNull())
    {
        mDiagnostics = new ConfigurationDiagnosticsDialog(mSession->Model(), mWindow);
        connect(
            mDiagnostics.data(), &ConfigurationDiagnosticsDialog::editColumnRequested, this, &ColumnMenus::EditColumn
        );
    }
    mDiagnostics->Refresh();
    mDiagnostics->show();
    mDiagnostics->raise();
    mDiagnostics->activateWindow();
}

QString ColumnMenus::ReasonNotToEdit() const
{
    if (mSession->IsSessionActive())
    {
        return mSession->IsLiveTailSession() ? tr("Stop the stream to change a column.")
                                             : tr("Wait until the log has been read.");
    }
    return mSession->Exporter()->IsRunning() ? tr("Wait until the export has finished.") : QString();
}

void ColumnMenus::EditColumn(int column)
{
    if (mSession.isNull() || mView.isNull())
    {
        return;
    }
    if (const QString reason = ReasonNotToEdit(); !reason.isEmpty())
    {
        mSession->ShowStatus(reason);
        return;
    }
    LogModel *const model = mSession->Model();
    if (column < 0 || column >= model->columnCount())
    {
        return;
    }
    const QPointer<LogSessionView> view = mView;
    ColumnEditor editor(model, column, mWindow);
    if (editor.exec() != QDialog::Accepted || view.isNull())
    {
        return;
    }
    view->ApplyColumnVisibility();
    view->FitColumns();
    emit columnEdited();
}
