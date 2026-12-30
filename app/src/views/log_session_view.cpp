#include "views/log_session_view.hpp"

#include "models/anchor_manager.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "support/keyboard_menu.hpp"
#include "support/qstring_path.hpp"
#include "theme/theme_control.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_table_view.hpp"
#include "views/merged_logs_notice.hpp"
#include "views/no_rows_notice.hpp"
#include "views/open_failure_strip.hpp"
#include "views/overview_rail_widget.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/support/theme.hpp>
#include <loglib/time/time_input.hpp>
#include <loglib/time/time_zone_context.hpp>

#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QDebug>
#include <QDialog>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QIntValidator>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QModelIndex>
#include <QPoint>
#include <QProgressBar>
#include <QPushButton>
#include <QRect>
#include <QScopeGuard>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QString>
#include <QVBoxLayout>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{

/** A column that is fitted to its text gets at most this share of the visible table. */
constexpr double WIDEST_FITTED_SHARE = 0.6;
/// `QProgressBar::setRange` upper bound for percent-mode ticks.
/// Matches the shell's `PROGRESS_PERCENT_MAX` (100).
constexpr int PROGRESS_PERCENT_MAX = 100;
/// Progress strip layout metrics in pixels.
constexpr int PROGRESS_STRIP_MARGIN_H = 4;
constexpr int PROGRESS_STRIP_MARGIN_V = 2;
constexpr int PROGRESS_STRIP_SPACING = 6;

/** Returns the text, or an empty one if there is none. */
QString TextOf(const std::optional<std::string> &text)
{
    return QString::fromStdString(text.value_or(std::string()));
}

/** Returns the style sheet of the header, with the colors that the theme names. */
QString HeaderStyle(const loglib::Theme *theme)
{
    QString style = QStringLiteral("padding: 8px; font-weight: bold;");
    if (theme != nullptr)
    {
        if (const QString color = TextOf(theme->table.headerBackground); !color.isEmpty())
        {
            style += QStringLiteral(" background-color: %1;").arg(color);
        }
        if (const QString color = TextOf(theme->table.headerForeground); !color.isEmpty())
        {
            style += QStringLiteral(" color: %1;").arg(color);
        }
    }
    return QStringLiteral("QHeaderView::section { %1 }").arg(style);
}
} // namespace

LogSessionView::LogSessionView(LogSession *session, ThemeControl *theme, QWidget *parent)
    : QWidget(parent), mSession(session)
{
    Q_ASSERT_X(mSession != nullptr, "LogSessionView", "session must not be null");
    Initialise(theme);
}

LogSessionView::LogSessionView(LogSession *session, QWidget *parent)
    : LogSessionView(session, nullptr, parent)
{
}

LogSessionView::~LogSessionView() = default;

LogSession *LogSessionView::Session() const noexcept
{
    return mSession.data();
}

void LogSessionView::Initialise(ThemeControl *theme)
{
    // The rail borrows the table, so construct the table first.
    // Parent both to this view and keep the hidden rail alive.
    // The rail stays outside the layout because `AttachOverviewRail`
    // reparents it into the table's reserved viewport margin.
    mTableView = new LogTableView(this);
    mTableView->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    // Bare test sessions may not have their model objects wired yet.
    LogFilterModel *filterProxy = nullptr;
    LogModel *sourceModel = nullptr;
    AnchorManager *anchors = nullptr;
    if (mSession != nullptr)
    {
        filterProxy = mSession->FilterProxy();
        sourceModel = mSession->Model();
        anchors = mSession->Anchors();
    }

    mOverviewRailModel = new OverviewRailModel(filterProxy, sourceModel, anchors, this);
    mOverviewRailWidget = new OverviewRailWidget(mOverviewRailModel, theme, mTableView, this);
    mOverviewRailWidget->hide();
    connect(mOverviewRailWidget, &OverviewRailWidget::proxyRowClicked, this, &LogSessionView::ScrollToProxyRow);

    mLayout = new QVBoxLayout(this);
    mLayout->setContentsMargins(0, 0, 0, 0);
    mLayout->setSpacing(0);
    mLayout->addWidget(mTableView, 1);

    // Wire model-dependent defaults here so a constructed view has
    // a valid selection model before navigation can run.
    if (filterProxy != nullptr)
    {
        mTableView->setModel(filterProxy);
    }
    if (anchors != nullptr)
    {
        mTableView->SetAnchorManager(anchors);
    }
    if (mSession != nullptr)
    {
        mTableView->SetStartPageCondition([session = mSession] {
            return session != nullptr && session->IsBlank() && !session->CanStartListening();
        });
        // The header would sort the table again if it reported the change, although the rows are sorted already.
        connect(mSession, &LogSession::sortRestored, this, [this] {
            QHeaderView *const header = mTableView->horizontalHeader();
            const QSignalBlocker blocker(header);
            const LogFilterModel *const filter = mSession->FilterProxy();
            header->setSortIndicator(filter->SortColumn(), filter->SortOrder());
        });
        connect(mSession->Loader(), &SessionLoader::sourceReset, this, &LogSessionView::ClearGotoStickyInputs);
        connect(mSession, &LogSession::presentationChanged, this, &LogSessionView::UpdateListenStrip);
        connect(mSession, &LogSession::openFailuresChanged, this, &LogSessionView::UpdateOpenFailures);
        connect(mSession, &LogSession::mergedLogsChanged, this, &LogSessionView::UpdateMergedLogsNotice);
        // Opening a log without valid rows changes no rows, but it changes the presentation.
        connect(mSession, &LogSession::presentationChanged, this, &LogSessionView::UpdateStartPage);
        connect(filterProxy, &QAbstractItemModel::rowsInserted, this, &LogSessionView::UpdateStartPage);
        connect(filterProxy, &QAbstractItemModel::rowsRemoved, this, &LogSessionView::UpdateStartPage);
        connect(filterProxy, &QAbstractItemModel::modelReset, this, &LogSessionView::UpdateStartPage);

        // The proxy was connected to the model first, so both counts are up to date here.
        for (const QAbstractItemModel *const rows : {
                 static_cast<const QAbstractItemModel *>(filterProxy),
                 static_cast<const QAbstractItemModel *>(sourceModel),
             })
        {
            connect(rows, &QAbstractItemModel::rowsInserted, this, &LogSessionView::UpdateNoRowsNotice);
            connect(rows, &QAbstractItemModel::rowsRemoved, this, &LogSessionView::UpdateNoRowsNotice);
            connect(rows, &QAbstractItemModel::modelReset, this, &LogSessionView::UpdateNoRowsNotice);
            connect(rows, &QAbstractItemModel::layoutChanged, this, &LogSessionView::UpdateNoRowsNotice);
        }
    }
    mTableView->setSelectionBehavior(QAbstractItemView::SelectRows);
    // The arrow keys go from cell to cell. Tab has to lead out of the table.
    mTableView->setTabKeyNavigation(false);
    setFocusProxy(mTableView);
    // ExtendedSelection: plain click replaces, Ctrl toggles, Shift
    // extends a range, drag is contiguous (Explorer/Excel idiom).
    mTableView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    mTableView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    // Per-level theme colours already partition rows; an extra
    // alternation stripe would make two rows of the same level
    // read as different. Secondary tables (Record Details,
    // Columns Manager) keep alternation since they're plain
    // property lists.
    mTableView->setAlternatingRowColors(false);
    mTableView->setSortingEnabled(true);
    // Start unsorted so the initial view matches source order; the
    // shell restores the persisted sort column after configuration
    // load. `-1` on a sortable header means "no sort indicator".
    mTableView->sortByColumn(-1, Qt::SortOrder::AscendingOrder);

    mTableView->setShowGrid(true);
    mTableView->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    mTableView->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    mTableView->setContextMenuPolicy(Qt::CustomContextMenu);
    logapp::OpenMenuWithKeys(mTableView);
    ApplyHeaderStyle(theme);

    if (auto *header = mTableView->horizontalHeader())
    {
        header->setSectionResizeMode(QHeaderView::Interactive);
        header->resizeSections(QHeaderView::Stretch);
        header->setStretchLastSection(true);
        header->setHighlightSections(false);
        header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        header->setSectionsMovable(true);
        // Cycle Asc -> Desc -> none. The "no sort" state restores
        // arrival order. Requires Qt 6.1+.
        header->setSortIndicatorClearable(true);
    }

    if (theme != nullptr)
    {
        const auto setCellFont = [this, theme] {
            const bool follows = mSession != nullptr && mSession->IsLiveTailSession() && mSession->FollowsNewest();
            mTableView->SetCellFont(theme->TableFont(), follows, theme->TableZoom());
            ReadChosenWidthsAgain();
        };
        setCellFont();
        connect(theme, &ThemeControl::tableFontChanged, this, setCellFont);
        mLevelCellDelegate = new LevelCellDelegate(theme, this);
    }
    if (mSession != nullptr)
    {
        ConnectAppearance(theme);
        ConnectColumns();
    }
}

void LogSessionView::ConnectAppearance(const ThemeControl *theme)
{
    // The session and its model follow the same signals. They were connected first, so they are up to date here.
    const LogModel *const model = mSession->Model();
    connect(model, &QAbstractItemModel::modelReset, this, &LogSessionView::UpdateLevelColumn);
    connect(model, &QAbstractItemModel::columnsInserted, this, &LogSessionView::UpdateLevelColumn);
    connect(model, &QAbstractItemModel::columnsRemoved, this, &LogSessionView::UpdateLevelColumn);
    connect(model, &QAbstractItemModel::columnsMoved, this, &LogSessionView::UpdateLevelColumn);
    connect(model, &LogModel::enumColumnsChanged, this, [this](EnumColumnsChangeReason reason, int /*columnIndex*/) {
        if (reason == EnumColumnsChangeReason::Grew)
        {
            return;
        }
        UpdateLevelColumn();
        // The row colors follow the level column. The rows themselves did not change, so nothing else repaints them.
        mTableView->viewport()->update();
    });
    if (theme != nullptr)
    {
        connect(theme, &ThemeControl::themeChanged, this, [this, theme] {
            UpdateLevelColumn();
            ApplyHeaderStyle(theme);
            // The cells with a color of their own take it from the model.
            mSession->Model()->RefreshAllRowStyles();
            // This also removes what a dialog in front of the table may have left behind.
            mTableView->viewport()->update();
            mTableView->horizontalHeader()->update();
            mTableView->verticalHeader()->update();
        });
    }

    const AppSettings &settings = mSession->Settings();
    const auto setCompactRows = [this](bool compact) {
        mTableView->SetCompactRows(compact, mSession->IsLiveTailSession() && mSession->FollowsNewest());
    };
    connect(&settings, &AppSettings::compactRowsChanged, this, setCompactRows);
    setCompactRows(settings.CompactRows());
    connect(&settings, &AppSettings::showLevelIconsChanged, this, &LogSessionView::UpdateLevelColumn);
    UpdateLevelColumn();

    const auto followDisplayOrder = [this] {
        const bool newestFirst = mSession->RowOrderProxy()->IsReversed();
        mTableView->SetTailEdge(newestFirst ? LogTableView::TailEdge::Top : LogTableView::TailEdge::Bottom);
    };
    connect(mSession, &LogSession::displayOrderApplied, this, followDisplayOrder);
    followDisplayOrder();

    connect(&settings, &AppSettings::overviewRailWidthChanged, this, [this](OverviewRailWidthMode width) {
        mOverviewRailWidget->SetWidthMode(width);
        mTableView->RefreshOverviewRailMargin();
    });
    connect(&settings, &AppSettings::showOverviewRailChanged, this, &LogSessionView::SetOverviewRailVisible);
    // The table reserves the margin when the rail is attached, so the width comes first.
    mOverviewRailWidget->SetWidthMode(settings.OverviewRailWidth());
    SetOverviewRailVisible(settings.ShowOverviewRail());
    connect(mOverviewRailWidget, &OverviewRailWidget::hideRequested, this, &LogSessionView::hideOverviewRailRequested);
}

void LogSessionView::SetOverviewRailVisible(bool visible)
{
    mWantsOverviewRail = visible;
    UpdateOverviewRail();
}

void LogSessionView::UpdateOverviewRail()
{
    if (mTableView == nullptr || mOverviewRailWidget == nullptr)
    {
        return;
    }
    // The rail and its margin would stand beside the start page with nothing to show.
    if (mWantsOverviewRail && (mStartPage == nullptr || mStartPage->isHidden()))
    {
        mTableView->AttachOverviewRail(mOverviewRailWidget);
        return;
    }
    mTableView->AttachOverviewRail(nullptr);
    mOverviewRailWidget->setParent(this);
    mOverviewRailWidget->hide();
    if (mOverviewRailModel != nullptr)
    {
        mOverviewRailModel->SetBucketCount(0);
    }
}

void LogSessionView::SelectSourceRow(int sourceRow)
{
    // Status presentation remains outside the session view.
    if (mSession == nullptr || mTableView == nullptr)
    {
        return;
    }
    auto *model = mSession->Model();
    auto *rowOrder = mSession->RowOrderProxy();
    auto *filterProxy = mSession->FilterProxy();
    if (model == nullptr || rowOrder == nullptr || filterProxy == nullptr)
    {
        return;
    }
    if (sourceRow < 0 || sourceRow >= model->rowCount())
    {
        // Caller's row is stale (evicted or session swap). Surface
        // it instead of silently no-oping. Shell wires this to a
        // status-bar message.
        emit rowNotVisible();
        return;
    }
    const QModelIndex sourceIdx = model->index(sourceRow, 0);
    const QModelIndex midIdx = rowOrder->mapFromSource(sourceIdx);
    if (!midIdx.isValid())
    {
        emit rowNotVisible();
        return;
    }
    const QModelIndex proxyIdx = mTableView->FirstShownCell(filterProxy->mapFromSource(midIdx).row());
    if (!proxyIdx.isValid())
    {
        emit rowNotVisible();
        return;
    }

    mTableView->clearSelection();
    // Centre so the user sees context around the anchor.
    mTableView->scrollTo(proxyIdx, QAbstractItemView::PositionAtCenter);
    mTableView->selectionModel()->select(proxyIdx, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    mTableView->selectionModel()->setCurrentIndex(proxyIdx, QItemSelectionModel::NoUpdate);
}

void LogSessionView::ScrollToProxyRow(int proxyRow, bool replaceSelection)
{
    // Explicit navigation requests follow-tail disengagement before scrolling.
    if (mSession == nullptr || mTableView == nullptr)
    {
        return;
    }
    auto *filterProxy = mSession->FilterProxy();
    if (filterProxy == nullptr)
    {
        return;
    }
    if (proxyRow < 0 || proxyRow >= filterProxy->rowCount())
    {
        // Silently no-op on a transient out-of-range so a drag
        // scrub stays smooth during insert / filter races.
        return;
    }
    const QModelIndex proxyIdx = mTableView->FirstShownCell(proxyRow);
    if (!proxyIdx.isValid())
    {
        return;
    }
    // Rail navigation is intentional browsing; ask the shell to
    // disengage Follow newest so a live-tail batch can't yank the
    // viewport back to the tail. `scrollTo` is programmatic and
    // wouldn't fire `userScrolledAwayFromTail` on its own.
    emit followTailDisengageRequested();
    mTableView->scrollTo(proxyIdx, QAbstractItemView::PositionAtCenter);
    if (replaceSelection)
    {
        // Fresh click: same "commit to row" semantics as
        // `SelectSourceRow`.
        mTableView->clearSelection();
        mTableView->selectionModel()->select(proxyIdx, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        mTableView->selectionModel()->setCurrentIndex(proxyIdx, QItemSelectionModel::NoUpdate);
    }
    // Drag scrub: scroll only, leave selection + current index
    // untouched so exploration doesn't clobber the last-clicked row.
}

void LogSessionView::CopyCurrentCell() const
{
    const QModelIndex cell = mTableView->currentIndex();
    if (const int row = SourceRowOf(cell); row >= 0)
    {
        // The table shows long values on one line, so the text comes from the log.
        const std::string text = mSession->Model()->Table().FormattedValueAt(
            static_cast<std::size_t>(row), static_cast<std::size_t>(cell.column())
        );
        QApplication::clipboard()->setText(QString::fromStdString(text));
    }
}

int LogSessionView::SourceRowOf(const QModelIndex &row) const
{
    if (mSession == nullptr || !row.isValid())
    {
        return -1;
    }
    return mSession->RowOrderProxy()->mapToSource(mSession->FilterProxy()->mapToSource(row)).row();
}

std::vector<std::size_t> LogSessionView::SourceRows(bool selectionOnly) const
{
    std::vector<std::size_t> rows;
    const QAbstractItemModel *const shown = mTableView->model();
    const int rowCount = shown->rowCount();
    // Asking the selection about each row would go through all of its ranges every time.
    std::vector<bool> wanted(static_cast<std::size_t>(rowCount), !selectionOnly);
    if (selectionOnly)
    {
        for (const QItemSelectionRange &range : mTableView->selectionModel()->selection())
        {
            std::fill(wanted.begin() + range.top(), wanted.begin() + range.bottom() + 1, true);
        }
    }
    for (int row = 0; row < rowCount; ++row)
    {
        if (!wanted[static_cast<std::size_t>(row)])
        {
            continue;
        }
        if (const int sourceRow = SourceRowOf(shown->index(row, 0)); sourceRow >= 0)
        {
            rows.push_back(static_cast<std::size_t>(sourceRow));
        }
    }
    return rows;
}

void LogSessionView::ConnectColumns()
{
    // The header was connected to the model first, so it has the new columns here.
    const LogModel *const model = mSession->Model();
    connect(model, &QAbstractItemModel::modelReset, this, &LogSessionView::ApplyColumnVisibility);
    // The header forgets which sections are hidden when a column moves while there are no rows.
    connect(model, &QAbstractItemModel::columnsMoved, this, &LogSessionView::ApplyColumnVisibility);

    QHeaderView *const header = mTableView->horizontalHeader();
    connect(header, &QHeaderView::sectionMoved, this, &LogSessionView::OnHeaderSectionMoved);
    connect(header, &QHeaderView::sortIndicatorChanged, this, [this](int column) {
        if (column >= 0)
        {
            mSession->DismissMergedLogs();
        }
    });
    if (const auto *const logHeader = qobject_cast<LogHeaderView *>(header); logHeader != nullptr)
    {
        connect(logHeader, &LogHeaderView::widthChosen, this, &LogSessionView::RememberWidth);
    }
    connect(mSession, &LogSession::cleared, this, [this] { mChosenWidths.clear(); });

    connect(mSession, &LogSession::configurationApplied, this, &LogSessionView::FitColumns);
    connect(mSession, &LogSession::firstLiveRowsArrived, this, &LogSessionView::FitColumns);
    connect(mSession->Loader(), &SessionLoader::loadingFinished, this, &LogSessionView::FitColumns);

    header->setContextMenuPolicy(Qt::CustomContextMenu);
    // The parser reads a copy of the columns while a log loads, so they cannot be moved then. The menu of the header
    // stays, because it can still hide, filter and sort.
    const auto lockColumns = [this, header] { header->setSectionsMovable(!mSession->IsSessionActive()); };
    connect(mSession, &LogSession::presentationChanged, this, lockColumns);
    lockColumns();
}

void LogSessionView::OnHeaderSectionMoved(int column, int oldPosition, int newPosition)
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
        mSession->Model()->MoveColumn(column, newPosition);
    }
    else
    {
        qWarning() << "The table header was not in the order of the columns. Column" << column << "was at"
                   << oldPosition;
        emit statusMessageRequested(tr("Couldn't apply column move; please try again."));
    }
    ResetHeaderOrder();
    ApplyColumnVisibility();
}

void LogSessionView::ResetHeaderOrder()
{
    QHeaderView *const header = mTableView->horizontalHeader();
    const QSignalBlocker blocker(header);
    // Moving a section shifts only the sections after it, so one pass is enough.
    for (int column = 0; column < header->count(); ++column)
    {
        header->moveSection(header->visualIndex(column), column);
    }
}

void LogSessionView::SetColumnVisible(int column, bool visible)
{
    LogModel *const model = mSession->Model();
    if (column < 0 || column >= model->columnCount())
    {
        return;
    }
    model->Table().SetColumnVisible(static_cast<std::size_t>(column), visible);
    mSession->DismissMergedLogs();
    QHeaderView *const header = mTableView->horizontalHeader();
    header->setSectionHidden(column, !visible);
    // Nothing in the table would show that the rows are still sorted.
    if (!visible && header->isSortIndicatorShown() && header->sortIndicatorSection() == column)
    {
        mTableView->sortByColumn(-1, Qt::AscendingOrder);
    }
    // The search looks only at visible columns.
    mSession->InvalidateFindMatches();
}

void LogSessionView::ApplyColumnVisibility()
{
    if (mSession == nullptr)
    {
        return;
    }
    QHeaderView *const header = mTableView->horizontalHeader();
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
    const std::size_t end = std::min(columns.size(), static_cast<std::size_t>(std::max(0, header->count())));
    for (std::size_t i = 0; i < end; ++i)
    {
        header->setSectionHidden(static_cast<int>(i), !columns[i].visible);
    }
    mSession->InvalidateFindMatches();
}

void LogSessionView::FitColumns()
{
    if (!mWasShown)
    {
        mFitPending = true;
        return;
    }
    mFitPending = false;
    QHeaderView *const header = mTableView->horizontalHeader();
    const int widest = static_cast<int>(mTableView->viewport()->width() * WIDEST_FITTED_SHARE);
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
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
            mTableView->resizeColumnToContents(column);
            if (header->sectionSize(column) > widest)
            {
                header->resizeSection(column, widest);
            }
        }
    }
}

void LogSessionView::RememberWidth(int column)
{
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
    if (column >= 0 && static_cast<std::size_t>(column) < columns.size())
    {
        mChosenWidths[columns[static_cast<std::size_t>(column)].keys] =
            mTableView->horizontalHeader()->sectionSize(column);
    }
}

void LogSessionView::ReadChosenWidthsAgain()
{
    if (mChosenWidths.empty() || mSession == nullptr)
    {
        return;
    }
    const QHeaderView *const header = mTableView->horizontalHeader();
    const std::vector<loglib::Column> &columns = mSession->Model()->Layout().Columns();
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

void LogSessionView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    mWasShown = true;
    if (mFitPending)
    {
        FitColumns();
    }
}

void LogSessionView::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::FontChange)
    {
        // The header has a style sheet, and such a widget does not take the font of its parent.
        QFont headerFont = font();
        headerFont.setBold(true);
        mTableView->horizontalHeader()->setFont(headerFont);
    }
}

void LogSessionView::ApplyHeaderStyle(const ThemeControl *theme)
{
    // Setting a style sheet also makes Qt read the colors of the palette again, so set it even if the text is the same.
    const loglib::Theme *const active = theme != nullptr ? &theme->Active() : nullptr;
    mTableView->horizontalHeader()->setStyleSheet(HeaderStyle(active));
}

void LogSessionView::UpdateLevelColumn()
{
    if (mSession == nullptr || mLevelCellDelegate == nullptr)
    {
        return;
    }
    const LogModel *const model = mSession->Model();

    // Detach in text mode (don't just rely on the delegate's
    // self-gate) so text-mode paints skip the proxy-chain walk
    // inside the delegate.
    const bool iconMode = model->LevelColumnInfo().ShowsIcons();
    const int newColumn = iconMode ? model->LevelColumnInfo().Index() : -1;

    // Detach from the previous column when the level column has
    // moved -- otherwise the delegate would suppress text on the
    // old column after a reload.
    if (mInstalledLevelDelegateColumn >= 0 && mInstalledLevelDelegateColumn != newColumn)
    {
        // `nullptr` reverts to the default delegate; Qt keeps
        // ownership of the delegate via the object tree.
        mTableView->setItemDelegateForColumn(mInstalledLevelDelegateColumn, nullptr);
        mInstalledLevelDelegateColumn = -1;
    }

    if (newColumn < 0)
    {
        return;
    }

    if (mInstalledLevelDelegateColumn == newColumn)
    {
        return;
    }

    mTableView->setItemDelegateForColumn(newColumn, mLevelCellDelegate);
    mInstalledLevelDelegateColumn = newColumn;
}

std::optional<LogSessionView::GotoTimestampParse> LogSessionView::ParseGotoTimestampInput(
    const QString &input, const std::vector<std::string> &columnParseFormats, std::chrono::system_clock::time_point now
)
{
    const QByteArray utf8 = input.toUtf8();
    const auto parsed = loglib::ParseTimeInput(
        std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size())), columnParseFormats, now
    );
    if (!parsed.has_value())
    {
        return std::nullopt;
    }
    return GotoTimestampParse{.micros = parsed->microseconds, .isNaive = parsed->isNaive};
}

void LogSessionView::PromptGotoLine()
{
    // Sticky input belongs to the session view; status rendering is external.
    if (mSession == nullptr)
    {
        return;
    }
    auto *model = mSession->Model();
    if (model == nullptr || model->rowCount() == 0)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }

    const int rowCount = model->rowCount();

    // A `QInputDialog` (rather than the static `getInt` helper) so
    // we can attach a `QIntValidator` and lean on Qt's accept-
    // blocking instead of re-validating after `exec`. The label
    // uses `QString::number` (not `QLocale`) to match the
    // validator, which has no group separator -- otherwise `en_US`
    // shows commas in a range the user cannot actually type.
    QInputDialog dialog(this);
    dialog.setWindowTitle(tr("Go to Line"));
    // Reminder: with newest-first display active, "line 1" is
    // still the earliest row (bottom of the list), not the top.
    dialog.setLabelText(tr("Line number (1 = earliest row; 1 - %1):").arg(QString::number(rowCount)));
    dialog.setInputMode(QInputDialog::TextInput);
    dialog.setTextEchoMode(QLineEdit::Normal);
    if (!mLastGotoLineInput.isEmpty())
    {
        dialog.setTextValue(mLastGotoLineInput);
    }
    if (auto *editor = dialog.findChild<QLineEdit *>())
    {
        editor->setValidator(new QIntValidator(1, rowCount, &dialog));
        editor->setPlaceholderText(tr("e.g. 12345"));
        editor->selectAll();
    }
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }

    const QString rawInput = dialog.textValue();
    mLastGotoLineInput = rawInput;
    ExecuteGotoLine(rawInput);
}

void LogSessionView::ExecuteGotoLine(const QString &input)
{
    // Read `rowCount` live (not captured before the modal) so a
    // shrink while the dialog was open -- FIFO eviction or session
    // swap -- is reflected in both the range check and the hint.
    if (mSession == nullptr)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }
    auto *model = mSession->Model();
    auto *rowOrder = mSession->RowOrderProxy();
    auto *filterProxy = mSession->FilterProxy();
    if (model == nullptr || rowOrder == nullptr || filterProxy == nullptr)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }
    const int currentRowCount = model->rowCount();
    if (currentRowCount == 0)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }

    bool ok = false;
    const int oneBased = input.toInt(&ok);
    if (!ok || oneBased < 1 || oneBased > currentRowCount)
    {
        emit statusMessageRequested(
            tr("Line %1 is out of range (1 - %2).").arg(input, QString::number(currentRowCount))
        );
        return;
    }

    // Print the caller-specific "filtered out" hint before
    // deferring to `SelectSourceRow`, which would otherwise show
    // the generic "Row is not currently visible" fallback.
    const int sourceRow = oneBased - 1;
    const QModelIndex sourceIdx = model->index(sourceRow, 0);
    const QModelIndex midIdx = rowOrder->mapFromSource(sourceIdx);
    const bool visible = midIdx.isValid() && filterProxy->mapFromSource(midIdx).isValid();
    if (!visible)
    {
        emit statusMessageRequested(tr("Line %1 is currently filtered out.").arg(QString::number(oneBased)));
        return;
    }

    // An error from the last try no longer applies.
    emit statusMessageRequested(QString());
    SelectSourceRow(sourceRow);
}

void LogSessionView::GotoParseErrorLines(const QString &source, quint64 firstLine, quint64 lastLine)
{
    if (mSession == nullptr)
    {
        return;
    }
    auto *model = mSession->Model();
    const auto *rowOrder = mSession->RowOrderProxy();
    const auto *filterProxy = mSession->FilterProxy();
    if (model == nullptr || rowOrder == nullptr || filterProxy == nullptr)
    {
        return;
    }

    // Line numbers restart in every file, so the row must come from the error's own source.
    const loglib::LogData &logData = model->Table().Data();
    std::vector<const loglib::LineSource *> sources;
    if (!source.isEmpty())
    {
        const std::filesystem::path sourcePath = logapp::QStringToFsPath(source);
        for (const auto &candidate : logData.Sources())
        {
            if (candidate != nullptr && candidate->Path() == sourcePath)
            {
                sources.push_back(candidate.get());
            }
        }
    }

    // A line that did not parse has no row, so the jump goes to the first row at or after the error. Rows of one source
    // are in line order. Error lines count from 1 and row line ids from 0.
    int sourceRow = -1;
    const std::span<const loglib::LogLine> lines = logData.Lines();
    for (std::size_t i = 0; i < lines.size(); ++i)
    {
        if (!source.isEmpty() && std::ranges::find(sources, lines[i].Source()) == sources.end())
        {
            continue;
        }
        const quint64 line = static_cast<quint64>(lines[i].LineId()) + 1;
        if (line >= firstLine)
        {
            sourceRow = static_cast<int>(i);
            break;
        }
    }
    const QString lineText =
        firstLine == lastLine ? QString::number(firstLine) : tr("%1-%2").arg(firstLine).arg(lastLine);
    if (sourceRow < 0)
    {
        emit statusMessageRequested(tr("No row at or after line %1.").arg(lineText));
        return;
    }

    const QModelIndex midIdx = rowOrder->mapFromSource(model->index(sourceRow, 0));
    if (!midIdx.isValid() || !filterProxy->mapFromSource(midIdx).isValid())
    {
        emit statusMessageRequested(tr("Line %1 is currently filtered out.").arg(lineText));
        return;
    }
    SelectSourceRow(sourceRow);
}

void LogSessionView::PromptGotoTimestamp()
{
    // Timestamp navigation uses the same modal and status-signal pattern.
    if (mSession == nullptr)
    {
        return;
    }
    auto *model = mSession->Model();
    if (model == nullptr || model->rowCount() == 0)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }

    const std::optional<std::size_t> timeColumn = loglib::FirstTimeColumnIndex(model->Layout());
    if (!timeColumn.has_value())
    {
        emit statusMessageRequested(tr("This log has no timestamp column."));
        return;
    }

    QInputDialog dialog(this);
    dialog.setWindowTitle(tr("Go to Timestamp"));
    // "local time" makes clear that a bare `YYYY-MM-DD HH:MM:SS`
    // is interpreted in the display TZ, matching the table.
    // Raw `Z`-suffixed values from the file hit the zoned parser
    // and are not shifted.
    dialog.setLabelText(tr("Timestamp (local time; ISO 8601 or -Nh / -Nm):"));
    dialog.setInputMode(QInputDialog::TextInput);
    dialog.setTextEchoMode(QLineEdit::Normal);
    dialog.setTextValue(mLastGotoTimestampInput);
    if (auto *editor = dialog.findChild<QLineEdit *>())
    {
        editor->setPlaceholderText(tr("e.g. 2024-04-28 12:34:56 (local) or -1h / -30m"));
        editor->selectAll();
    }
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }

    ExecuteGotoTimestamp(dialog.textValue(), std::chrono::system_clock::now());
}

void LogSessionView::ExecuteGotoTimestamp(const QString &input, std::chrono::system_clock::time_point now)
{
    // Read model + config live -- mirrors `ExecuteGotoLine`.
    if (mSession == nullptr)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }
    auto *model = mSession->Model();
    if (model == nullptr || model->rowCount() == 0)
    {
        emit statusMessageRequested(tr("No log loaded."));
        return;
    }
    const auto &layout = model->Layout();
    const std::optional<std::size_t> timeColumn = loglib::FirstTimeColumnIndex(layout);
    if (!timeColumn.has_value())
    {
        emit statusMessageRequested(tr("This log has no timestamp column."));
        return;
    }
    const int timeCol = static_cast<int>(*timeColumn);

    // Update the sticky input before the parse so a garbage value
    // the user wants to correct is retained on the next open.
    mLastGotoTimestampInput = input;

    const std::optional<GotoTimestampParse> parsed =
        ParseGotoTimestampInput(input, layout.Columns()[static_cast<std::size_t>(timeCol)].parseFormats, now);
    if (!parsed.has_value())
    {
        emit statusMessageRequested(tr("Could not parse timestamp."));
        return;
    }
    // Stored cell timestamps are UTC, and a log value with no zone was
    // read in the display zone. Naive user input is a display-zone
    // wall-clock instant, so it needs the same local -> UTC shift.
    // `TimeZoneContext::LocalToUtc` handles DST edge cases.
    const int64_t targetMicros = parsed->isNaive ? model->TimeZone().LocalToUtc(parsed->micros) : parsed->micros;

    const int sourceRow = mSession->FindFirstRowAtOrAfterTimestamp(timeCol, targetMicros);
    if (sourceRow < 0)
    {
        emit statusMessageRequested(tr("No visible row at or after that time."));
        return;
    }
    // An error from the last try no longer applies.
    emit statusMessageRequested(QString());
    SelectSourceRow(sourceRow);
}

void LogSessionView::JumpToNewestRow()
{
    // Navigation uses only the bound model chain and table view.
    if (mSession == nullptr || mTableView == nullptr)
    {
        return;
    }
    auto *model = mSession->Model();
    auto *rowOrder = mSession->RowOrderProxy();
    auto *filterProxy = mSession->FilterProxy();
    if (model == nullptr || rowOrder == nullptr || filterProxy == nullptr)
    {
        return;
    }
    const int sourceRowCount = model->rowCount();
    if (sourceRowCount <= 0)
    {
        return;
    }

    // Use the view's tail edge as the single source of truth.
    // `RowOrderProxyModel::IsReversed()` is kept in lockstep with
    // it, but the view is what the user actually sees.
    const bool tailIsTop = (mTableView->GetTailEdge() == LogTableView::TailEdge::Top);

    // Stage 1: map source-newest through the proxy chain. Lands
    // on the absolute newest line under sort + filter when it
    // survives the filter.
    const QModelIndex sourceIndex = model->index(sourceRowCount - 1, 0);
    const QModelIndex midIndex = rowOrder->mapFromSource(sourceIndex);
    QModelIndex proxyIndex = filterProxy->mapFromSource(midIndex);

    // Stage 2: source-newest is filtered out (common under live
    // tail with a level/error filter). Walk backwards from newest
    // and take the first source row that survives the proxy. The
    // walk is bounded so a filter excluding the entire tail can't
    // turn an O(1) jump into an O(N) GUI-thread scan.
    if (!proxyIndex.isValid())
    {
        constexpr int JUMP_FALLBACK_WALK_LIMIT = 256;
        const int maxOffset = std::min(sourceRowCount - 1, JUMP_FALLBACK_WALK_LIMIT);
        for (int offset = 1; offset <= maxOffset; ++offset)
        {
            const QModelIndex candidateSource = model->index(sourceRowCount - 1 - offset, 0);
            const QModelIndex candidateMid = rowOrder->mapFromSource(candidateSource);
            const QModelIndex candidateProxy = filterProxy->mapFromSource(candidateMid);
            if (candidateProxy.isValid())
            {
                proxyIndex = candidateProxy;
                break;
            }
        }
    }

    // Stage 3: snap to the proxy's visual tail so the pill click
    // always moves the viewport instead of silently doing nothing.
    if (!proxyIndex.isValid())
    {
        const int proxyRowCount = filterProxy->rowCount();
        if (proxyRowCount <= 0)
        {
            // Nothing visible to scroll to. Clear the pending
            // announcement -- it can't refer to any row.
            mTableView->AcknowledgePendingNewRows();
            return;
        }
        const int targetRow = tailIsTop ? 0 : (proxyRowCount - 1);
        proxyIndex = filterProxy->index(targetRow, 0);
        if (!proxyIndex.isValid())
        {
            return;
        }
    }

    const auto position = tailIsTop ? QAbstractItemView::PositionAtTop : QAbstractItemView::PositionAtBottom;
    // New rows reach the scroll bar's range only in the next layout pass.
    // Without this, `scrollTo` stops at the old maximum, one batch short.
    mTableView->doItemsLayout();
    mTableView->scrollTo(mTableView->FirstShownCell(proxyIndex.row()), position);
}

void LogSessionView::JumpToAnchor(bool forward)
{
    // Status feedback is emitted instead of rendered directly.
    if (mSession == nullptr || mTableView == nullptr)
    {
        return;
    }
    auto *anchors = mSession->Anchors();
    auto *model = mSession->Model();
    auto *rowOrder = mSession->RowOrderProxy();
    auto *filterProxy = mSession->FilterProxy();
    if (anchors == nullptr || model == nullptr || rowOrder == nullptr || filterProxy == nullptr)
    {
        return;
    }
    if (anchors->Empty())
    {
        emit statusMessageRequested(tr("No anchors set."));
        return;
    }

    const QAbstractItemModel *proxyModel = mTableView->model();
    if (proxyModel == nullptr)
    {
        return;
    }
    const int proxyRowCount = proxyModel->rowCount();
    if (proxyRowCount <= 0)
    {
        emit statusMessageRequested(tr("No anchored rows are currently visible."));
        return;
    }

    // Enumerate anchors rather than walking every proxy row: the
    // anchor count is bounded by user clicks while the proxy can
    // be tens of thousands of rows deep on a streaming session.
    const auto anchorEntries = anchors->Entries();
    std::vector<int> anchoredProxyRows;
    anchoredProxyRows.reserve(anchorEntries.size());
    for (const auto &entry : anchorEntries)
    {
        const AnchorManager::Key key{.locator = entry.pathKey, .lineId = entry.lineId};
        const int sourceRow = model->Anchors().RowOf(key);
        if (sourceRow < 0)
        {
            // Anchor outlived its row.
            continue;
        }
        const QModelIndex sourceIdx = model->index(sourceRow, 0);
        const QModelIndex midIdx = rowOrder->mapFromSource(sourceIdx);
        if (!midIdx.isValid())
        {
            continue;
        }
        const QModelIndex proxyIdx = filterProxy->mapFromSource(midIdx);
        if (!proxyIdx.isValid())
        {
            // Anchor is filtered out.
            continue;
        }
        anchoredProxyRows.push_back(proxyIdx.row());
    }

    if (anchoredProxyRows.empty())
    {
        // Anchors exist but every one is filtered out.
        emit statusMessageRequested(tr("No anchored rows are currently visible."));
        return;
    }

    // Sort into proxy-row order so next/previous match what the
    // user sees, not insertion / lineId order.
    std::ranges::sort(anchoredProxyRows);
    // Dedup so cross-file lineId collisions count as one stop.
    anchoredProxyRows.erase(std::ranges::unique(anchoredProxyRows).begin(), anchoredProxyRows.end());

    // Use the current index (survives Ctrl-click selection moves);
    // with no current index, start before / past the visible range
    // so the first step lands on the first / last anchored row.
    int currentProxyRow = -1;
    if (const QModelIndex curProxy = mTableView->currentIndex(); curProxy.isValid())
    {
        currentProxyRow = curProxy.row();
    }
    if (currentProxyRow < 0)
    {
        currentProxyRow = forward ? -1 : proxyRowCount;
    }

    int targetProxyRow = -1;
    if (forward)
    {
        // First anchor strictly past the cursor.
        const auto it = std::ranges::upper_bound(anchoredProxyRows, currentProxyRow);
        targetProxyRow = (it != anchoredProxyRows.end()) ? *it : anchoredProxyRows.front();
    }
    else
    {
        // Last anchor strictly before the cursor.
        const auto it = std::ranges::lower_bound(anchoredProxyRows, currentProxyRow);
        targetProxyRow = (it != anchoredProxyRows.begin()) ? *(it - 1) : anchoredProxyRows.back();
    }

    const QModelIndex proxyIdx = mTableView->FirstShownCell(targetProxyRow);
    if (!proxyIdx.isValid())
    {
        return;
    }

    mTableView->clearSelection();
    mTableView->scrollTo(proxyIdx, QAbstractItemView::PositionAtCenter);
    mTableView->selectionModel()->select(proxyIdx, QItemSelectionModel::Select | QItemSelectionModel::Rows);
    mTableView->selectionModel()->setCurrentIndex(proxyIdx, QItemSelectionModel::NoUpdate);
}

void LogSessionView::EnsureProgressStrip()
{
    if (mProgressStrip != nullptr)
    {
        return;
    }
    // Lazy construction so an empty session that never runs a
    // background operation stays free of the widget overhead.
    // Sits below the table in the outer `QVBoxLayout` (added at
    // ctor time; the strip becomes the second layout entry).
    mProgressStrip = new QWidget(this);
    mProgressStrip->setObjectName(QStringLiteral("sessionProgressStrip"));
    auto *stripLayout = new QHBoxLayout(mProgressStrip);
    stripLayout->setContentsMargins(
        PROGRESS_STRIP_MARGIN_H, PROGRESS_STRIP_MARGIN_V, PROGRESS_STRIP_MARGIN_H, PROGRESS_STRIP_MARGIN_V
    );
    stripLayout->setSpacing(PROGRESS_STRIP_SPACING);

    mProgressLabel = new QLabel(mProgressStrip);
    mProgressLabel->setObjectName(QStringLiteral("sessionProgressLabel"));
    mProgressBar = new QProgressBar(mProgressStrip);
    mProgressBar->setObjectName(QStringLiteral("sessionProgressBar"));
    mProgressBar->setRange(0, PROGRESS_PERCENT_MAX);
    mProgressBar->setValue(0);
    mProgressBar->setTextVisible(true);
    mProgressCancelButton = new QPushButton(tr("Cancel"), mProgressStrip);
    mProgressCancelButton->setObjectName(QStringLiteral("sessionProgressCancelButton"));

    stripLayout->addWidget(mProgressLabel, 0);
    stripLayout->addWidget(mProgressBar, 1);
    stripLayout->addWidget(mProgressCancelButton, 0);

    mProgressStrip->hide();
    connect(mProgressCancelButton, &QPushButton::clicked, this, [this]() { emit progressCancelRequested(); });

    // Append below the table (which is already at layout index 0
    // from the ctor). The rail widget is parented on `this` but
    // NOT in the layout (see ctor comment about `AttachOverviewRail`),
    // so this addition doesn't perturb the rail's attach dance.
    if (mLayout != nullptr)
    {
        mLayout->addWidget(mProgressStrip, 0);
    }
}

void LogSessionView::SetStartPage(QWidget *page)
{
    mStartPage = page;
    page->hide();
    page->setParent(this);
    mTableView->installEventFilter(this);
    mTableView->viewport()->installEventFilter(this);
    UpdateStartPage();
}

void LogSessionView::PlaceStartPage()
{
    const QWidget *const rows = mTableView->viewport();
    mStartPage->setGeometry(QRect(rows->mapTo(this, QPoint(0, 0)), rows->size()));
}

void LogSessionView::UpdateStartPage()
{
    if (mStartPage == nullptr)
    {
        return;
    }
    const bool wanted = mTableView->ShowsStartPage();
    if (wanted == !mStartPage->isHidden())
    {
        return;
    }
    // In a tab that is not selected, this is what gets the focus when it is.
    const QWidget *const focused = isVisible() ? window()->focusWidget() : focusWidget();
    if (wanted)
    {
        PlaceStartPage();
        mStartPage->raise();
        mStartPage->show();
        UpdateOverviewRail();
        setFocusProxy(mStartPage->focusProxy());
        if (focused == mTableView)
        {
            mStartPage->setFocus(Qt::OtherFocusReason);
        }
        return;
    }
    setFocusProxy(mTableView);
    const bool hadFocus = mStartPage->isAncestorOf(focused);
    if (hadFocus)
    {
        mTableView->setFocus(Qt::OtherFocusReason);
    }
    mStartPage->hide();
    UpdateOverviewRail();
    if (hadFocus && !mTableView->isEnabled())
    {
        mFocusDuringOperation = window()->focusWidget();
    }
}

void LogSessionView::TakeFocusBack()
{
    QWidget *const last = focusWidget();
    // Qt gives the focus to the table in a new tab, also while the start page covers it.
    const bool isCovered = last == mTableView && mStartPage != nullptr && !mStartPage->isHidden();
    (last != nullptr && !isCovered ? last : this)->setFocus(Qt::OtherFocusReason);
}

bool LogSessionView::eventFilter(QObject *watched, QEvent *event)
{
    if (mStartPage != nullptr && (event->type() == QEvent::Resize || event->type() == QEvent::Move))
    {
        PlaceStartPage();
    }
    return QWidget::eventFilter(watched, event);
}

void LogSessionView::UpdateNoRowsNotice()
{
    if (mSession == nullptr)
    {
        return;
    }
    const int rows = mSession->Model()->rowCount();
    if (rows == 0 || mSession->FilterProxy()->rowCount() > 0)
    {
        if (mNoRowsNotice != nullptr)
        {
            mNoRowsNotice->hide();
        }
        return;
    }
    if (mNoRowsNotice == nullptr)
    {
        mNoRowsNotice = new NoRowsNotice(mTableView);
        connect(mNoRowsNotice, &NoRowsNotice::clearFiltersRequested, this, &LogSessionView::clearFiltersRequested);
        connect(mNoRowsNotice, &NoRowsNotice::advancedFilterRequested, this, &LogSessionView::advancedFilterRequested);
    }
    mNoRowsNotice->SetHiddenRows(rows);
    mNoRowsNotice->raise();
    mNoRowsNotice->show();
}

void LogSessionView::UpdateOpenFailures()
{
    if (mSession == nullptr)
    {
        return;
    }
    if (mFailureStrip == nullptr)
    {
        if (mSession->OpenFailures().empty())
        {
            return;
        }
        mFailureStrip = new OpenFailureStrip(this);
        connect(
            mFailureStrip, &OpenFailureStrip::openAnotherFileRequested, this, &LogSessionView::openAnotherFileRequested
        );
        connect(
            mFailureStrip, &OpenFailureStrip::regexTemplatesRequested, this, &LogSessionView::regexTemplatesRequested
        );
        connect(
            mFailureStrip,
            &OpenFailureStrip::changeAddressRequested,
            this,
            &LogSessionView::changeFailedAddressRequested
        );
        connect(mFailureStrip, &OpenFailureStrip::closeRequested, mSession, &LogSession::ClearOpenFailures);
        mLayout->insertWidget(0, mFailureStrip);
    }
    mFailureStrip->Show(mSession->OpenFailures());
    UpdateListenStrip();
}

void LogSessionView::UpdateMergedLogsNotice()
{
    const auto count = static_cast<int>(mSession->MergedLogs().size());
    if (mMergedLogsNotice == nullptr)
    {
        if (count == 0)
        {
            return;
        }
        mMergedLogsNotice = new MergedLogsNotice(this);
        connect(mMergedLogsNotice, &MergedLogsNotice::splitRequested, this, &LogSessionView::separateTabsRequested);
        connect(mMergedLogsNotice, &MergedLogsNotice::closeRequested, mSession, &LogSession::DismissMergedLogs);
        // Directly over the table, so that a line about a failure is above it.
        mLayout->insertWidget(mLayout->indexOf(mTableView), mMergedLogsNotice);
    }
    mMergedLogsNotice->SetLogCount(count);
    mMergedLogsNotice->setVisible(count > 0);
}

void LogSessionView::UpdateListenStrip()
{
    // The strip about a failed attempt takes its place until the user closes it or opens something.
    if (mSession == nullptr || !mSession->CanStartListening() || !mSession->OpenFailures().empty())
    {
        if (mListenStrip != nullptr)
        {
            mListenStrip->hide();
        }
        return;
    }
    EnsureListenStrip();
    const QString address = mSession->PresentationSnapshot().sourceLabel;
    const QString &error = mSession->ListenError();
    mListenLabel->setText(
        error.isEmpty() ? tr("This tab is not listening on %1.").arg(address)
                        : tr("Could not listen on %1: %2").arg(address, error)
    );
    mListenStrip->show();
}

void LogSessionView::EnsureListenStrip()
{
    if (mListenStrip != nullptr)
    {
        return;
    }
    mListenStrip = new QWidget(this);
    mListenStrip->setObjectName(QStringLiteral("listenStrip"));
    mListenLabel = new QLabel(mListenStrip);
    mListenLabel->setObjectName(QStringLiteral("listenLabel"));
    // The text can come from a file.
    mListenLabel->setTextFormat(Qt::PlainText);
    mListenLabel->setWordWrap(true);
    auto *const start = new QPushButton(tr("Start Listening"), mListenStrip);
    start->setObjectName(QStringLiteral("startListeningButton"));
    auto *const change = new QPushButton(tr("Change Address\u2026"), mListenStrip);
    change->setObjectName(QStringLiteral("changeAddressButton"));
    connect(start, &QPushButton::clicked, this, &LogSessionView::startListeningRequested);
    connect(change, &QPushButton::clicked, this, &LogSessionView::changeAddressRequested);

    auto *const layout = new QHBoxLayout(mListenStrip);
    layout->setContentsMargins(
        PROGRESS_STRIP_MARGIN_H, PROGRESS_STRIP_MARGIN_V, PROGRESS_STRIP_MARGIN_H, PROGRESS_STRIP_MARGIN_V
    );
    layout->setSpacing(PROGRESS_STRIP_SPACING);
    layout->addWidget(mListenLabel, 1);
    layout->addWidget(start);
    layout->addWidget(change);
    mLayout->insertWidget(0, mListenStrip);
}

void LogSessionView::ShowOperationProgress(const QString &label, int percent)
{
    EnsureProgressStrip();
    mProgressLabel->setText(label);
    if (percent < 0)
    {
        // Busy indicator: `min == max == 0` renders as marching
        // ants in the platform style.
        mProgressBar->setRange(0, 0);
    }
    else
    {
        if (mProgressBar->minimum() != 0 || mProgressBar->maximum() != PROGRESS_PERCENT_MAX)
        {
            mProgressBar->setRange(0, PROGRESS_PERCENT_MAX);
        }
        mProgressBar->setValue(std::clamp(percent, 0, PROGRESS_PERCENT_MAX));
    }
    // `isHidden()` (not `isVisible()`) so the request-to-show is
    // honoured even when the outer view hasn't been placed into a
    // shown ancestor yet (typical test-fixture path).
    if (mProgressStrip->isHidden())
    {
        mProgressStrip->show();
    }
}

void LogSessionView::UpdateOperationProgress(const QString &label, int percent)
{
    if (mProgressStrip == nullptr || mProgressStrip->isHidden())
    {
        // Update on a hidden strip is a caller error (they should
        // have used `ShowOperationProgress` first). Silently no-op
        // rather than construct-then-hide, which would leak
        // widgets on rapid tick-without-show paths. `isHidden()`
        // (not `isVisible()`) so a strip whose ancestor hasn't
        // been shown yet still counts as "user asked us to show".
        return;
    }
    mProgressLabel->setText(label);
    if (percent < 0)
    {
        mProgressBar->setRange(0, 0);
    }
    else
    {
        if (mProgressBar->minimum() != 0 || mProgressBar->maximum() != PROGRESS_PERCENT_MAX)
        {
            mProgressBar->setRange(0, PROGRESS_PERCENT_MAX);
        }
        mProgressBar->setValue(std::clamp(percent, 0, PROGRESS_PERCENT_MAX));
    }
}

void LogSessionView::HideOperationProgress()
{
    if (mProgressStrip == nullptr || mProgressStrip->isHidden())
    {
        return;
    }
    mProgressStrip->hide();
    // Reset so a future show starts from a known state rather than
    // flashing the last percentage of the previous operation.
    if (mProgressBar != nullptr)
    {
        mProgressBar->setRange(0, PROGRESS_PERCENT_MAX);
        mProgressBar->setValue(0);
    }
    if (mProgressLabel != nullptr)
    {
        mProgressLabel->clear();
    }
}

bool LogSessionView::IsOperationProgressVisible() const noexcept
{
    // `isHidden()` inverts the "show requested" flag; unlike
    // `isVisible()` it doesn't consult ancestor visibility, which
    // matches what a caller means when they ask "did we show the
    // strip to the user (given an on-screen tab)?".
    return mProgressStrip != nullptr && !mProgressStrip->isHidden();
}

void LogSessionView::SetContentEnabled(bool enabled)
{
    if (mTableView != nullptr)
    {
        const bool hadFocus = isVisible() && mTableView->isEnabled() && window()->focusWidget() == mTableView;
        mTableView->setEnabled(enabled);
        if (!enabled && hadFocus)
        {
            // Qt has moved the focus to some other widget.
            mFocusDuringOperation = window()->focusWidget();
        }
    }
    if (mOverviewRailWidget != nullptr)
    {
        mOverviewRailWidget->setEnabled(enabled);
    }
    if (enabled && mFocusDuringOperation != nullptr)
    {
        // Take the focus back, unless the user has moved it.
        if (isVisible() && window()->focusWidget() == mFocusDuringOperation)
        {
            setFocus(Qt::OtherFocusReason);
        }
        mFocusDuringOperation = nullptr;
    }
}

bool LogSessionView::IsContentEnabled() const noexcept
{
    return mTableView == nullptr || mTableView->isEnabled();
}
