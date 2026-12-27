#include "window/column_menus.hpp"

#include "dialogs/column_editor.hpp"
#include "dialogs/columns_manager_dialog.hpp"
#include "dialogs/configuration_diagnostics_dialog.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "support/column_labels.hpp"
#include "support/menu_text.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "window/filter_controller.hpp"

#include <loglib/config/column_layout.hpp>

#include <QAction>
#include <QChar>
#include <QDialog>
#include <QHeaderView>
#include <QMenu>
#include <QPoint>
#include <QWidget>

#include <vector>

namespace
{

/** The triangles that the table header shows. They are not part of a translated text, so that they stay the same. */
constexpr QChar ASCENDING_MARK(u'\u25B2');
constexpr QChar DESCENDING_MARK(u'\u25BC');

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
    clearSort->setEnabled(false);
    connect(clearSort, &QAction::triggered, this, [this] {
        if (!mView.isNull())
        {
            mView->TableView()->sortByColumn(-1, Qt::AscendingOrder);
        }
    });
    connect(sortMenu, &QMenu::aboutToShow, this, [this, sortMenu] {
        sortMenu->clear();
        sortMenu->addAction(mClearSort);
        sortMenu->addSeparator();
        AppendSortEntries(sortMenu);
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
    const auto updateClearSort = [this, rows] { mClearSort->setEnabled(rows->SortColumn() >= 0); };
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

    // Values of another type have no sensible order.
    const auto health = model->ColumnHealth(index);
    const bool mismatched = health.has_value() && health->presentSlots > health->matchingSlots;
    entry->setEnabled(model->rowCount() > 0 && !mismatched);
    if (mismatched)
    {
        entry->setToolTip(
            tr("This column's data does not match its configured type, so sorting is disabled. "
               "Open Configuration Diagnostics to inspect or change the type.")
        );
        menu->setToolTipsVisible(true);
    }
    OnTriggered(entry, model->Layout().Columns()[column], [view = mView, order](int current) {
        view->TableView()->sortByColumn(current, order);
    });
}

void ColumnMenus::FillSortMenu(QMenu *menu)
{
    menu->clear();
    AppendSortEntries(menu);
}

void ColumnMenus::AppendSortEntries(QMenu *menu)
{
    if (mSession.isNull())
    {
        return;
    }
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
    if (const QString note = logapp::NoVisibleColumnNote(columns); !note.isEmpty())
    {
        menu->addAction(note)->setEnabled(false);
        return;
    }
    const std::vector<QString> labels = logapp::ColumnLabels(columns);
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (!columns[i].visible)
        {
            continue;
        }
        const QString name = tr("\"%1\"").arg(logapp::LiteralMenuText(labels[i]));
        AppendSortEntry(menu, i, Qt::AscendingOrder, QString(ASCENDING_MARK) + QLatin1Char(' ') + name);
        AppendSortEntry(menu, i, Qt::DescendingOrder, QString(DESCENDING_MARK) + QLatin1Char(' ') + name);
    }
}

void ColumnMenus::AppendColumnToggles(QMenu *menu)
{
    if (mSession.isNull())
    {
        return;
    }
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
    if (columns.empty())
    {
        menu->addAction(logapp::NoVisibleColumnNote(columns))->setEnabled(false);
        return;
    }
    const std::vector<QString> labels = logapp::ColumnLabels(columns);
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        QAction *const entry = menu->addAction(logapp::LiteralMenuText(labels[i]));
        entry->setCheckable(true);
        entry->setChecked(columns[i].visible);
        OnTriggered(entry, columns[i], [view = mView, entry](int current) {
            view->SetColumnVisible(current, entry->isChecked());
        });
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
    OnTriggered(menu->addAction(tr("Edit Column \"%1\"\u2026").arg(name)), clicked, [this](int current) {
        EditColumn(current);
    });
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

void ColumnMenus::EditColumn(int column)
{
    if (mSession.isNull() || mView.isNull())
    {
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
