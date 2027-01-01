#include "views/log_session_view.hpp"

#include "models/anchor_manager.hpp"
#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "models/overview_rail_model.hpp"
#include "models/row_order_proxy_model.hpp"
#include "session/log_session.hpp"
#include "session/session_description.hpp"
#include "session/session_loader.hpp"
#include "settings/app_settings.hpp"
#include "support/keyboard_menu.hpp"
#include "theme/theme_control.hpp"
#include "views/column_view.hpp"
#include "views/goto_navigator.hpp"
#include "views/level_cell_delegate.hpp"
#include "views/log_table_view.hpp"
#include "views/merged_logs_notice.hpp"
#include "views/no_rows_notice.hpp"
#include "views/open_failure_strip.hpp"
#include "views/overview_rail_widget.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/support/theme.hpp>

#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QLabel>
#include <QModelIndex>
#include <QPoint>
#include <QProgressBar>
#include <QPushButton>
#include <QRect>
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

namespace
{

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

LogSessionView::LogSessionView(LogSession *session, QWidget *parent)
    : QWidget(parent), mSession(session)
{
    Q_ASSERT_X(mSession != nullptr, "LogSessionView", "session must not be null");
    Initialise();

    // Another configuration brings its own rules, and those are what Undo Changes goes back to from then on.
    const auto takeRules = [this] {
        if (mUiState.rulesBeforeEditing.has_value())
        {
            mUiState.rulesBeforeEditing = mSession->View().highlightRules;
        }
    };
    connect(mSession, &LogSession::configurationApplied, this, takeRules);
    connect(mSession, &LogSession::cleared, this, takeRules);
    connect(mSession, &LogSession::streamingProgressReset, this, [this] { mFollowsNewest = true; });
    // What the user chose for the old rows does not fit the new ones.
    connect(mSession->Model(), &QAbstractItemModel::modelReset, this, [this] {
        mUiState.bucketSize.reset();
        mUiState.record.reset();
    });
}

LogSessionView::~LogSessionView() = default;

LogSession *LogSessionView::Session() const noexcept
{
    return mSession.data();
}

void LogSessionView::Initialise()
{
    const ThemeControl *const theme = &mSession->Theme();

    // The rail borrows the table, so construct the table first.
    // Parent both to this view and keep the hidden rail alive.
    // The rail stays outside the layout because `AttachOverviewRail`
    // reparents it into the table's reserved viewport margin.
    mTableView = new LogTableView(this);
    mTableView->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    LogFilterModel *const filterProxy = mSession->FilterProxy();
    LogModel *const sourceModel = mSession->Model();
    AnchorManager *const anchors = mSession->Anchors();

    mOverviewRailModel = new OverviewRailModel(filterProxy, sourceModel, anchors, this);
    mOverviewRailWidget = new OverviewRailWidget(mOverviewRailModel, *theme, mTableView, this);
    mOverviewRailWidget->hide();
    connect(mOverviewRailWidget, &OverviewRailWidget::proxyRowClicked, this, &LogSessionView::ScrollToProxyRow);

    mLayout = new QVBoxLayout(this);
    mLayout->setContentsMargins(0, 0, 0, 0);
    mLayout->setSpacing(0);
    mLayout->addWidget(mTableView, 1);

    // A view has a selection model as soon as it is constructed, so navigation can run at once.
    mTableView->setModel(filterProxy);
    mTableView->SetAnchorManager(anchors);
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
    connect(mSession, &LogSession::presentationChanged, this, &LogSessionView::UpdateListenStrip);
    connect(mSession->Loader(), &SessionLoader::openFailuresChanged, this, &LogSessionView::UpdateOpenFailures);
    connect(mSession->Loader(), &SessionLoader::mergedLogsChanged, this, &LogSessionView::UpdateMergedLogsNotice);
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

    mColumns = new ColumnView(*mSession, *mTableView, this);
    connect(mColumns, &ColumnView::statusMessageRequested, this, &LogSessionView::statusMessageRequested);

    const auto setCellFont = [this, theme] {
        const bool follows = mSession->Source().IsLive() && mFollowsNewest;
        mTableView->SetCellFont(theme->TableFont(), follows, theme->TableZoom());
        mColumns->ReadChosenWidthsAgain();
    };
    setCellFont();
    connect(theme, &ThemeControl::tableFontChanged, this, setCellFont);
    mLevelCellDelegate = new LevelCellDelegate(*theme, this);
    ConnectAppearance();
    mNavigator = new GotoNavigator(*mSession, *mTableView, this);
    connect(mNavigator, &GotoNavigator::statusMessageRequested, this, &LogSessionView::statusMessageRequested);
}

void LogSessionView::ConnectAppearance()
{
    const ThemeControl *const theme = &mSession->Theme();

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
    connect(theme, &ThemeControl::themeChanged, this, [this] {
        UpdateLevelColumn();
        ApplyHeaderStyle();
        // The cells with a color of their own take it from the model.
        mSession->Model()->RefreshAllRowStyles();
        // This also removes what a dialog in front of the table may have left behind.
        mTableView->viewport()->update();
        mTableView->horizontalHeader()->update();
        mTableView->verticalHeader()->update();
    });

    const AppSettings &settings = mSession->Settings();
    const auto setCompactRows = [this](bool compact) {
        mTableView->SetCompactRows(compact, mSession->Source().IsLive() && mFollowsNewest);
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

void LogSessionView::ScrollToProxyRow(int proxyRow, bool replaceSelection)
{
    // Explicit navigation requests follow-tail disengagement before scrolling.
    if (mSession == nullptr || mTableView == nullptr)
    {
        return;
    }
    auto *filterProxy = mSession->FilterProxy();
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
    mTableView->horizontalHeader()->setStyleSheet(HeaderStyle(mSession->Theme().Active()));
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
        if (mSession->Loader()->OpenFailures().empty())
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
        connect(
            mFailureStrip, &OpenFailureStrip::closeRequested, mSession->Loader(), &SessionLoader::ClearOpenFailures
        );
        mLayout->insertWidget(0, mFailureStrip);
    }
    mFailureStrip->Show(mSession->Loader()->OpenFailures());
    UpdateListenStrip();
}

void LogSessionView::UpdateMergedLogsNotice()
{
    const auto count = static_cast<int>(mSession->Loader()->MergedLogs().size());
    if (mMergedLogsNotice == nullptr)
    {
        if (count == 0)
        {
            return;
        }
        mMergedLogsNotice = new MergedLogsNotice(this);
        connect(mMergedLogsNotice, &MergedLogsNotice::splitRequested, this, &LogSessionView::separateTabsRequested);
        connect(
            mMergedLogsNotice, &MergedLogsNotice::closeRequested, mSession->Loader(), &SessionLoader::DismissMergedLogs
        );
        // Directly over the table, so that a line about a failure is above it.
        mLayout->insertWidget(mLayout->indexOf(mTableView), mMergedLogsNotice);
    }
    mMergedLogsNotice->SetLogCount(count);
    mMergedLogsNotice->setVisible(count > 0);
}

void LogSessionView::UpdateListenStrip()
{
    // The strip about a failed attempt takes its place until the user closes it or opens something.
    if (mSession == nullptr || !mSession->CanStartListening() || !mSession->Loader()->OpenFailures().empty())
    {
        if (mListenStrip != nullptr)
        {
            mListenStrip->hide();
        }
        return;
    }
    EnsureListenStrip();
    const QString address = LabelsOf(*mSession).sourceLabel;
    const QString &error = mSession->Loader()->ListenError();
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
