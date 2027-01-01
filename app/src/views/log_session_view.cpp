#include "views/log_session_view.hpp"

#include "models/anchor_manager.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "settings/app_settings.hpp"
#include "support/keyboard_menu.hpp"
#include "theme/theme_control.hpp"
#include "views/column_view.hpp"
#include "views/goto_navigator.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_table_view.hpp"
#include "views/overview_rail_widget.hpp"
#include "views/progress_strip.hpp"
#include "views/tab_notice_area.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/support/theme.hpp>

#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QFont>
#include <QHeaderView>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QModelIndex>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QString>
#include <QVBoxLayout>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace logapp
{

namespace
{

/** Returns the text, or an empty one if there is none. */
QString TextOf(const std::optional<std::string> &text)
{
    return QString::fromStdString(text.value_or(std::string()));
}

/** Returns the style sheet of the header, with the colors that the theme names. */
QString HeaderStyle(const loglib::Theme &theme)
{
    QString style = QStringLiteral("padding: 8px; font-weight: bold;");
    if (const QString color = TextOf(theme.table.headerBackground); !color.isEmpty())
    {
        style += QStringLiteral(" background-color: %1;").arg(color);
    }
    if (const QString color = TextOf(theme.table.headerForeground); !color.isEmpty())
    {
        style += QStringLiteral(" color: %1;").arg(color);
    }
    return QStringLiteral("QHeaderView::section { %1 }").arg(style);
}
} // namespace

LogSessionView::LogSessionView(LogSession &session, QWidget *parent)
    : QWidget(parent), mSession(session)
{
    Initialise();

    // Another configuration brings its own rules, and those are what Undo Changes goes back to from then on.
    const auto takeRules = [this] {
        if (mUiState.rulesBeforeEditing.has_value())
        {
            mUiState.rulesBeforeEditing = mSession.View().highlightRules;
        }
    };
    connect(&mSession, &LogSession::configurationApplied, this, takeRules);
    connect(&mSession, &LogSession::cleared, this, takeRules);
    connect(&mSession, &LogSession::streamingProgressReset, this, [this] { mFollowsNewest = true; });
    // What the user chose for the old rows does not fit the new ones.
    connect(mSession.Model(), &QAbstractItemModel::modelReset, this, [this] {
        mUiState.bucketSize.reset();
        mUiState.record.reset();
    });
}

LogSessionView::~LogSessionView() = default;

void LogSessionView::SetCommands(const TabCommands &commands)
{
    mNotices->SetCommands(commands);
    mOverviewRailAction = commands.overviewRail;
}

void LogSessionView::Initialise()
{
    const ThemeControl *const theme = &mSession.Theme();

    // The rail borrows the table, so construct the table first.
    // Parent both to this view and keep the hidden rail alive.
    // The rail stays outside the layout because `AttachOverviewRail`
    // reparents it into the table's reserved viewport margin.
    mTableView = new LogTableView(this);
    mTableView->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    LogFilterModel *const filterProxy = mSession.FilterProxy();
    LogModel *const sourceModel = mSession.Model();
    AnchorManager *const anchors = mSession.Anchors();

    mOverviewRailModel = new OverviewRailModel(filterProxy, sourceModel, anchors, this);
    mOverviewRailWidget = new OverviewRailWidget(mOverviewRailModel, *theme, mTableView, this);
    mOverviewRailWidget->hide();
    connect(mOverviewRailWidget, &OverviewRailWidget::proxyRowClicked, this, &LogSessionView::ScrollToProxyRow);

    // A view has a selection model as soon as it is constructed, so navigation can run at once.
    mTableView->setModel(filterProxy);
    mTableView->SetAnchorManager(anchors);
    // The header would sort the table again if it reported the change, although the rows are sorted already.
    connect(&mSession, &LogSession::sortRestored, this, [this] {
        QHeaderView *const header = mTableView->horizontalHeader();
        const QSignalBlocker blocker(header);
        const LogFilterModel *const filter = mSession.FilterProxy();
        header->setSortIndicator(filter->SortColumn(), filter->SortOrder());
    });

    mNotices = new TabNoticeArea(mSession, *mTableView, this);
    connect(mNotices, &TabNoticeArea::startPageShownChanged, this, [this] { UpdateOverviewRail(); });
    mProgress = new ProgressStrip(this);

    auto *const layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(mNotices, 1);
    layout->addWidget(mProgress);
    setFocusProxy(mNotices);

    mTableView->setSelectionBehavior(QAbstractItemView::SelectRows);
    // The arrow keys go from cell to cell. Tab has to lead out of the table.
    mTableView->setTabKeyNavigation(false);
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
    OpenMenuWithKeys(mTableView);
    ApplyHeaderStyle();

    if (auto *header = mTableView->horizontalHeader())
    {
        header->setSectionResizeMode(QHeaderView::Interactive);
        header->resizeSections(QHeaderView::Stretch);
        header->setStretchLastSection(true);
        header->setHighlightSections(false);
        header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        header->setSectionsMovable(true);
        // Cycle ascending, descending, none. Without a sort the rows are in arrival order.
        header->setSortIndicatorClearable(true);
    }

    mColumns = new ColumnView(mSession, *mTableView, this);
    connect(mColumns, &ColumnView::statusMessageRequested, this, &LogSessionView::statusMessageRequested);

    const auto setCellFont = [this, theme] {
        const bool follows = mSession.Source().IsLive() && mFollowsNewest;
        mTableView->SetCellFont(theme->TableFont(), follows, theme->TableZoom());
        mColumns->ReadChosenWidthsAgain();
    };
    setCellFont();
    connect(theme, &ThemeControl::tableFontChanged, this, setCellFont);
    mLevelCellDelegate = new LevelCellDelegate(*theme, this);
    ConnectAppearance();
    mNavigator = new GotoNavigator(mSession, *mTableView, this);
    connect(mNavigator, &GotoNavigator::statusMessageRequested, this, &LogSessionView::statusMessageRequested);
}

void LogSessionView::ConnectAppearance()
{
    const ThemeControl *const theme = &mSession.Theme();

    // The session and its model follow the same signals. They were connected first, so they are up to date here.
    const LogModel *const model = mSession.Model();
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
    connect(theme, &ThemeControl::themeChanged, this, [this] {
        UpdateLevelColumn();
        ApplyHeaderStyle();
        // The cells with a color of their own take it from the model.
        mSession.Model()->RefreshAllRowStyles();
        // This also removes what a dialog in front of the table may have left behind.
        mTableView->viewport()->update();
        mTableView->horizontalHeader()->update();
        mTableView->verticalHeader()->update();
    });

    const AppSettings &settings = mSession.Settings();
    const auto setCompactRows = [this](bool compact) {
        mTableView->SetCompactRows(compact, mSession.Source().IsLive() && mFollowsNewest);
    };
    connect(&settings, &AppSettings::compactRowsChanged, this, setCompactRows);
    setCompactRows(settings.CompactRows());
    connect(&settings, &AppSettings::showLevelIconsChanged, this, &LogSessionView::UpdateLevelColumn);
    UpdateLevelColumn();

    const auto followDisplayOrder = [this] {
        const bool newestFirst = mSession.RowOrderProxy()->IsReversed();
        mTableView->SetTailEdge(newestFirst ? LogTableView::TailEdge::Top : LogTableView::TailEdge::Bottom);
    };
    connect(&mSession, &LogSession::displayOrderApplied, this, followDisplayOrder);
    followDisplayOrder();

    connect(&settings, &AppSettings::overviewRailWidthChanged, this, [this](OverviewRailWidthMode width) {
        mOverviewRailWidget->SetWidthMode(width);
        mTableView->RefreshOverviewRailMargin();
    });
    connect(&settings, &AppSettings::showOverviewRailChanged, this, &LogSessionView::SetOverviewRailVisible);
    // The table reserves the margin when the rail is attached, so the width comes first.
    mOverviewRailWidget->SetWidthMode(settings.OverviewRailWidth());
    SetOverviewRailVisible(settings.ShowOverviewRail());
    // The rail is hidden for all tabs, so this goes through the preference.
    connect(mOverviewRailWidget, &OverviewRailWidget::hideRequested, this, [this] {
        if (mOverviewRailAction != nullptr && mOverviewRailAction->isChecked())
        {
            mOverviewRailAction->trigger();
        }
    });
}

void LogSessionView::SetOverviewRailVisible(bool visible)
{
    mWantsOverviewRail = visible;
    UpdateOverviewRail();
}

void LogSessionView::UpdateOverviewRail()
{
    // The rail and its margin would stand beside the start page with nothing to show.
    if (mWantsOverviewRail && !mNotices->ShowsStartPage())
    {
        mTableView->AttachOverviewRail(mOverviewRailWidget);
        return;
    }
    mTableView->AttachOverviewRail(nullptr);
    mOverviewRailWidget->setParent(this);
    mOverviewRailWidget->hide();
    mOverviewRailModel->SetBucketCount(0);
}

void LogSessionView::ScrollToProxyRow(int proxyRow, bool replaceSelection)
{
    // Explicit navigation requests follow-tail disengagement before scrolling.
    auto *filterProxy = mSession.FilterProxy();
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
        const std::string text = mSession.Model()->Table().FormattedValueAt(
            static_cast<std::size_t>(row), static_cast<std::size_t>(cell.column())
        );
        QApplication::clipboard()->setText(QString::fromStdString(text));
    }
}

int LogSessionView::SourceRowOf(const QModelIndex &row) const
{
    if (!row.isValid())
    {
        return -1;
    }
    return mSession.RowOrderProxy()->mapToSource(mSession.FilterProxy()->mapToSource(row)).row();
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

void LogSessionView::ApplyHeaderStyle()
{
    // Setting a style sheet also makes Qt read the colors of the palette again, so set it even if the text is the same.
    mTableView->horizontalHeader()->setStyleSheet(HeaderStyle(mSession.Theme().Active()));
}

void LogSessionView::UpdateLevelColumn()
{
    const LogModel *const model = mSession.Model();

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

void LogSessionView::JumpToNewestRow()
{
    auto *model = mSession.Model();
    auto *rowOrder = mSession.RowOrderProxy();
    auto *filterProxy = mSession.FilterProxy();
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

void LogSessionView::SetStartPage(QWidget *page)
{
    mNotices->SetStartPage(page);
}

void LogSessionView::TakeFocusBack()
{
    QWidget *const last = focusWidget();
    // Qt gives the focus to the table in a new tab, also while the start page covers it.
    const bool isCovered = last == mTableView && mNotices->ShowsStartPage();
    (last != nullptr && !isCovered ? last : this)->setFocus(Qt::OtherFocusReason);
}

void LogSessionView::SetContentEnabled(bool enabled)
{
    // The rail first, because the table can take the focus back.
    mOverviewRailWidget->setEnabled(enabled);
    mNotices->SetTableEnabled(enabled);
}

bool LogSessionView::IsContentEnabled() const noexcept
{
    return mTableView->isEnabled();
}

} // namespace logapp
