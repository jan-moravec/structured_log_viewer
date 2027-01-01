#include "views/column_view.hpp"

#include "models/log_model.hpp"
#include "session/find_matches.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "views/log_header_view.hpp"
#include "views/log_table_view.hpp"

#include <loglib/config/log_configuration.hpp>

#include <QDebug>
#include <QEvent>
#include <QHeaderView>
#include <QScopeGuard>
#include <QSignalBlocker>

#include <algorithm>
#include <cstddef>

namespace logapp
{

namespace
{

/** A column that is fitted to its text gets at most this share of the visible table. */
constexpr double WIDEST_FITTED_SHARE = 0.6;

} // namespace

ColumnView::ColumnView(LogSession &session, LogTableView &table, QObject *parent)
    : QObject(parent), mSession(session), mTable(table)
{
    // The header was connected to the model first, so it has the new columns here.
    const LogModel *const model = session.Model();
    connect(model, &QAbstractItemModel::modelReset, this, &ColumnView::ApplyVisibility);
    // The header forgets which sections are hidden when a column moves while there are no rows.
    connect(model, &QAbstractItemModel::columnsMoved, this, &ColumnView::ApplyVisibility);

    QHeaderView *const header = table.horizontalHeader();
    connect(header, &QHeaderView::sectionMoved, this, &ColumnView::OnHeaderSectionMoved);
    connect(header, &QHeaderView::sortIndicatorChanged, this, [this](int column) {
        if (column >= 0)
        {
            mSession.Loader()->DismissMergedLogs();
        }
    });
    if (const auto *const logHeader = qobject_cast<LogHeaderView *>(header); logHeader != nullptr)
    {
        connect(logHeader, &LogHeaderView::widthChosen, this, &ColumnView::RememberWidth);
    }
    connect(&session, &LogSession::cleared, this, [this] { mChosenWidths.clear(); });

    connect(&session, &LogSession::configurationApplied, this, &ColumnView::Fit);
    connect(&session, &LogSession::firstLiveRowsArrived, this, &ColumnView::Fit);
    connect(session.Loader(), &SessionLoader::loadingFinished, this, &ColumnView::Fit);

    header->setContextMenuPolicy(Qt::CustomContextMenu);
    // The parser reads a copy of the columns while a log loads, so they cannot be moved then. The menu of the header
    // stays, because it can still hide, filter and sort.
    const auto lockColumns = [this, header] { header->setSectionsMovable(!mSession.Source().IsActive()); };
    connect(&session, &LogSession::presentationChanged, this, lockColumns);
    lockColumns();

    table.installEventFilter(this);
}

bool ColumnView::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Show && watched == &mTable)
    {
        mWasShown = true;
        if (mFitPending)
        {
            Fit();
        }
    }
    return QObject::eventFilter(watched, event);
}

void ColumnView::OnHeaderSectionMoved(int column, int oldPosition, int newPosition)
{
    if (mMovingColumn)
    {
        return;
    }
    mMovingColumn = true;
    const auto guard = qScopeGuard([this] { mMovingColumn = false; });

    // The columns move in the model, and the header always shows them in that order. If it did not, the position would
    // name another column.
    if (oldPosition == column)
    {
        mSession.Model()->MoveColumn(column, newPosition);
    }
    else
    {
        qWarning() << "The table header was not in the order of the columns. Column" << column << "was at"
                   << oldPosition;
        emit statusMessageRequested(tr("Couldn't apply column move; please try again."));
    }
    ResetHeaderOrder();
    ApplyVisibility();
}

void ColumnView::ResetHeaderOrder()
{
    QHeaderView *const header = mTable.horizontalHeader();
    const QSignalBlocker blocker(header);
    // Moving a section shifts only the sections after it, so one pass is enough.
    for (int column = 0; column < header->count(); ++column)
    {
        header->moveSection(header->visualIndex(column), column);
    }
}

void ColumnView::SetVisible(int column, bool visible)
{
    LogModel *const model = mSession.Model();
    if (column < 0 || column >= model->columnCount())
    {
        return;
    }
    model->Table().SetColumnVisible(static_cast<std::size_t>(column), visible);
    mSession.Loader()->DismissMergedLogs();
    QHeaderView *const header = mTable.horizontalHeader();
    header->setSectionHidden(column, !visible);
    // Nothing in the table would show that the rows are still sorted.
    if (!visible && header->isSortIndicatorShown() && header->sortIndicatorSection() == column)
    {
        mTable.sortByColumn(-1, Qt::AscendingOrder);
    }
    // The search looks only at visible columns.
    mSession.Find().Invalidate();
    mSession.MarkUnsaved();
}

void ColumnView::ApplyVisibility()
{
    QHeaderView *const header = mTable.horizontalHeader();
    const std::vector<loglib::Column> &columns = mSession.Model()->Layout().Columns();
    const std::size_t end = std::min(columns.size(), static_cast<std::size_t>(std::max(0, header->count())));
    for (std::size_t i = 0; i < end; ++i)
    {
        header->setSectionHidden(static_cast<int>(i), !columns[i].visible);
    }
    mSession.Find().Invalidate();
}

void ColumnView::Fit()
{
    if (!mWasShown)
    {
        mFitPending = true;
        return;
    }
    mFitPending = false;
    QHeaderView *const header = mTable.horizontalHeader();
    const int widest = static_cast<int>(mTable.viewport()->width() * WIDEST_FITTED_SHARE);
    const std::vector<loglib::Column> &columns = mSession.Model()->Layout().Columns();
    for (int column = 0; column < header->count(); ++column)
    {
        const auto position = static_cast<std::size_t>(column);
        if (const auto chosen =
                position < columns.size() ? mChosenWidths.find(columns[position].keys) : mChosenWidths.end();
            chosen != mChosenWidths.end())
        {
            // A hidden column keeps the width for when it is shown.
            header->resizeSection(column, chosen->second);
        }
        // The last column fills the rest. Measuring a column reads rows, so skip those that are not shown.
        else if (column < header->count() - 1 && !header->isSectionHidden(column))
        {
            mTable.resizeColumnToContents(column);
            if (header->sectionSize(column) > widest)
            {
                header->resizeSection(column, widest);
            }
        }
    }
}

void ColumnView::RememberWidth(int column)
{
    const std::vector<loglib::Column> &columns = mSession.Model()->Layout().Columns();
    if (column >= 0 && static_cast<std::size_t>(column) < columns.size())
    {
        mChosenWidths[columns[static_cast<std::size_t>(column)].keys] = mTable.horizontalHeader()->sectionSize(column);
    }
}

void ColumnView::ReadChosenWidthsAgain()
{
    if (mChosenWidths.empty())
    {
        return;
    }
    const QHeaderView *const header = mTable.horizontalHeader();
    const std::vector<loglib::Column> &columns = mSession.Model()->Layout().Columns();
    for (int column = 0; column < header->count(); ++column)
    {
        const auto position = static_cast<std::size_t>(column);
        // The header does not tell the width of a hidden column.
        if (position >= columns.size() || header->isSectionHidden(column))
        {
            continue;
        }
        if (const auto chosen = mChosenWidths.find(columns[position].keys); chosen != mChosenWidths.end())
        {
            chosen->second = header->sectionSize(column);
        }
    }
}

} // namespace logapp
