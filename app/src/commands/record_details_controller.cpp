#include "commands/record_details_controller.hpp"

#include "commands/filter_controller.hpp"
#include "dialogs/record_details_window.hpp"
#include "docks/record_details_dock.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "views/record_details_widget.hpp"

#include <QAbstractItemView>
#include <QItemSelectionModel>
#include <QModelIndex>
#include <QWidget>

namespace logapp
{

namespace
{

/** Gives the dock or a window the font of the log text, now and whenever it changes. */
template <class View> void FollowLogFont(View *view, const ThemeControl &theme)
{
    view->SetLogFont(theme.LogFont());
    QObject::connect(&theme, &ThemeControl::logFontChanged, view, [view, &theme] {
        view->SetLogFont(theme.LogFont());
    });
}

} // namespace

RecordDetailsController::RecordDetailsController(
    RecordDetailsDock *dock,
    FilterController *filters,
    const ThemeControl &theme,
    RememberedState &remembered,
    QWidget *window
)
    : QObject(window), mDock(dock), mTheme(&theme), mRemembered(remembered), mWindow(window)
{
    // A window of its own shows a copy, whose row may be gone, so only the dock can filter.
    connect(dock->Widget(), &RecordDetailsWidget::fieldMenuOpening, this, [this, filters](QMenu *menu, int field) {
        if (!mSession.isNull())
        {
            filters->AppendValueEntries(menu, mDock->CurrentSourceRow(), field);
        }
    });
    connect(dock, &RecordDetailsDock::openInNewWindowRequested, this, &RecordDetailsController::OpenWindow);
    connect(&theme, &ThemeControl::themeChanged, dock->Widget(), &RecordDetailsWidget::RefreshPalette);
    FollowLogFont(dock->Widget(), theme);
}

void RecordDetailsController::Bind(LogSession *session, LogSessionView *view)
{
    mConnections.Clear();
    mSession = session;
    mView = view;
    if (session == nullptr || view == nullptr)
    {
        return;
    }
    const LogTableView *const table = view->TableView();
    mConnections += connect(
        table->selectionModel(),
        &QItemSelectionModel::currentRowChanged,
        this,
        &RecordDetailsController::FollowSelection
    );
    mConnections += connect(table, &QAbstractItemView::doubleClicked, this, &RecordDetailsController::ShowRow);
    mConnections += connect(table, &LogTableView::detailsRequested, this, &RecordDetailsController::ShowRow);
}

void RecordDetailsController::ShowRow(const QModelIndex &row)
{
    const int sourceRow = mView.isNull() ? -1 : mView->SourceRowOf(row);
    if (sourceRow < 0)
    {
        return;
    }
    mDock->ShowSourceRow(sourceRow);
    // A window that was never shown has not arranged its docks yet.
    if (mDock->isHidden() && mWindow->isVisible())
    {
        mDock->setVisible(true);
    }
    mDock->raise();
}

void RecordDetailsController::FollowSelection()
{
    if (mView.isNull() || !mDock->IsVisibleForRefresh())
    {
        return;
    }
    const int sourceRow = mView->SourceRowOf(mView->TableView()->currentIndex());
    if (sourceRow < 0)
    {
        mDock->Clear();
    }
    else if (mDock->CurrentSourceRow() != sourceRow)
    {
        mDock->ShowSourceRow(sourceRow);
    }
}

void RecordDetailsController::OpenWindow(int sourceRow)
{
    if (mSession.isNull() || sourceRow < 0 || sourceRow >= mSession->Model()->rowCount())
    {
        return;
    }
    const RecordDetailsContent content = BuildRecordDetailsContent(*mSession->Model(), sourceRow);
    if (!content.valid)
    {
        return;
    }
    auto *const window = new RecordDetailsWindow(content, mRemembered, mWindow);
    connect(mTheme, &ThemeControl::themeChanged, window, &RecordDetailsWindow::RefreshPalette);
    FollowLogFont(window, *mTheme);
    window->show();
    window->raise();
    window->activateWindow();
}

} // namespace logapp
