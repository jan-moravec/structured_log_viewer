#include "views/log_table_view.hpp"

#include "models/anchor_manager.hpp"
#include "theme/theme_control.hpp"
#include "views/jump_to_tail_pill.hpp"
#include "views/log_cell_delegate.hpp"

#include "models/log_model.hpp"

#include <QAbstractItemModel>
#include <QAbstractProxyModel>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QHeaderView>
#include <QIcon>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QMetaObject>
#include <QObject>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPersistentModelIndex>
#include <QPoint>
#include <QRect>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSize>
#include <QString>
#include <QStyle>
#include <QStyleOptionHeader>
#include <QStyleOptionViewItem>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <optional>
#include <utility>

namespace
{
/// Logical-pixel gap between the pill and the tail-side viewport
/// edge. Leaves room for the scrollbar's thumb / arrow indicator.
constexpr int PILL_VIEWPORT_MARGIN_PX = 12;

/** The space above and below the text of a row together. */
constexpr int ROW_PADDING_PX = 8;
constexpr int COMPACT_ROW_PADDING_PX = 4;

/** Returns how wide a letter of the font is. The letters of some fonts differ, so it is the mean of common ones. */
qreal LetterWidth(const QFont &font)
{
    const QString letters = QStringLiteral("abcdefghijklmnopqrstuvwxyz0123456789");
    return QFontMetricsF(font).horizontalAdvance(letters) / static_cast<qreal>(letters.size());
}
} // namespace

LogHeaderView::LogHeaderView(Qt::Orientation orientation, QWidget *parent)
    : QHeaderView(orientation, parent)
{
    // A header made by hand ignores clicks; only the default header that
    // `QTableView` creates is clickable. Click-to-sort needs this.
    setSectionsClickable(true);
    // A column that moves takes its width to another position, which is not a new width.
    connect(this, &QHeaderView::sectionMoved, this, [this] { mWidthsAtPress.clear(); });
}

void LogHeaderView::CenterIconAlignmentForIconOnlySection(QStyleOptionHeader *option)
{
    if (option != nullptr && option->text.isEmpty() && !option->icon.isNull())
    {
        option->iconAlignment = Qt::AlignCenter;
    }
}

void LogHeaderView::mousePressEvent(QMouseEvent *event)
{
    mWidthsAtPress = Widths();
    QHeaderView::mousePressEvent(event);
}

void LogHeaderView::mouseReleaseEvent(QMouseEvent *event)
{
    QHeaderView::mouseReleaseEvent(event);
    ReportChangedWidths(mWidthsAtPress);
    mWidthsAtPress.clear();
}

void LogHeaderView::mouseDoubleClickEvent(QMouseEvent *event)
{
    const std::vector<int> before = Widths();
    // The table fits the column while this call runs.
    QHeaderView::mouseDoubleClickEvent(event);
    ReportChangedWidths(before);
    // The release that follows must not report the same change again.
    mWidthsAtPress.clear();
}

std::vector<int> LogHeaderView::Widths() const
{
    std::vector<int> widths;
    widths.reserve(static_cast<std::size_t>(count()));
    for (int column = 0; column < count(); ++column)
    {
        widths.push_back(sectionSize(column));
    }
    return widths;
}

void LogHeaderView::ReportChangedWidths(const std::vector<int> &before)
{
    if (before.size() != static_cast<std::size_t>(count()))
    {
        return;
    }
    int last = count() - 1;
    while (last >= 0 && isSectionHidden(logicalIndex(last)))
    {
        --last;
    }
    for (int position = 0; position < count(); ++position)
    {
        const int column = logicalIndex(position);
        if (position != last && !isSectionHidden(column) &&
            sectionSize(column) != before[static_cast<std::size_t>(column)])
        {
            emit widthChosen(column);
        }
    }
}

void LogHeaderView::initStyleOptionForIndex(QStyleOptionHeader *option, int logicalIndex) const
{
    QHeaderView::initStyleOptionForIndex(option, logicalIndex);
    const QRect label = LabelArea(*option, QRect(0, 0, sectionSize(logicalIndex), height()));
    int textWidth = label.width() - (option->icon.isNull() ? 0 : IconSize() + Margin());
    if (const QIcon funnel = FunnelOf(logicalIndex); !funnel.isNull())
    {
        if (HasRoomForFunnel(label))
        {
            textWidth -= IconSize() + Margin();
        }
        else
        {
            // That the column is filtered matters more than its usual icon.
            option->icon = funnel;
        }
    }
    // The style can draw the header in bold.
    QFont bold = font();
    bold.setBold(true);
    const QString text = QFontMetrics(bold).elidedText(option->text, Qt::ElideRight, std::max(textWidth, 0));
    // Dots alone say nothing, so leave the place to the icon.
    option->text = !option->icon.isNull() && text.size() <= 1 && text != option->text ? QString() : text;
    if (FunnelOf(logicalIndex).isNull() || !HasRoomForFunnel(label))
    {
        CenterIconAlignmentForIconOnlySection(option);
    }
}

void LogHeaderView::paintSection(QPainter *painter, const QRect &rect, int logicalIndex) const
{
    QHeaderView::paintSection(painter, rect, logicalIndex);
    const QIcon funnel = FunnelOf(logicalIndex);
    if (funnel.isNull())
    {
        return;
    }
    QStyleOptionHeader option;
    initStyleOption(&option);
    QHeaderView::initStyleOptionForIndex(&option, logicalIndex);
    const QRect label = LabelArea(option, rect);
    if (HasRoomForFunnel(label))
    {
        const QSize size(IconSize(), IconSize());
        funnel.paint(painter, QStyle::alignedRect(layoutDirection(), Qt::AlignRight | Qt::AlignVCenter, size, label));
    }
}

QSize LogHeaderView::sectionSizeFromContents(int logicalIndex) const
{
    const QSize size = QHeaderView::sectionSizeFromContents(logicalIndex);
    return FunnelOf(logicalIndex).isNull() ? size : size + QSize(IconSize() + Margin(), 0);
}

QIcon LogHeaderView::FunnelOf(int logicalIndex) const
{
    return model() != nullptr
               ? model()->headerData(logicalIndex, orientation(), LogModelItemDataRole::HeaderFunnelRole).value<QIcon>()
               : QIcon();
}

QRect LogHeaderView::LabelArea(QStyleOptionHeader option, const QRect &section) const
{
    option.rect = section;
    return style()->subElementRect(QStyle::SE_HeaderLabel, &option, this);
}

bool LogHeaderView::HasRoomForFunnel(const QRect &label) const
{
    return label.width() >= (2 * IconSize()) + Margin();
}

int LogHeaderView::IconSize() const
{
    return style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, this);
}

int LogHeaderView::Margin() const
{
    return style()->pixelMetric(QStyle::PM_HeaderMargin, nullptr, this);
}

LogTableView::LogTableView(QWidget *parent)
    : QTableView(parent)
{
    setAcceptDrops(true);

    // Qt takes ownership and deletes the previous default header.
    setHorizontalHeader(new LogHeaderView(Qt::Horizontal, this));
    mCellDelegate = new LogCellDelegate(this);
    setItemDelegate(mCellDelegate);
    // Rows are one line high, so a text that is too long ends at the edge of the cell and not after a word.
    setWordWrap(false);

    const QScrollBar *vbar = verticalScrollBar();

    // Edge-triggered scroll detection gated on `mNextValueChangeIsUser`
    // so non-user changes (programmatic `scrollTo`, `endInsertRows`
    // clamping, our anchor restore) cannot disengage Follow newest.
    connect(vbar, &QAbstractSlider::valueChanged, this, &LogTableView::OnVerticalScrollValueChanged);

    // Row inserts that grow `maximum` without moving `value` don't
    // fire `valueChanged`; the range hook keeps `mAtTailEdge`
    // fresh so a user at the previous tail does not silently fall
    // behind.
    connect(vbar, &QAbstractSlider::rangeChanged, this, &LogTableView::OnVerticalScrollRangeChanged);

    // `actionTriggered` covers every user-initiated scrollbar action
    // (arrow / track clicks, Page Up / Down, Home / End, drag, wheel
    // on the scrollbar) and fires synchronously before the resulting
    // `valueChanged`, so the flag we set here is still true when the
    // value-change handler runs.
    connect(vbar, &QAbstractSlider::actionTriggered, this, [this](int) { mNextValueChangeIsUser = true; });

    // Floating "jump to newest" pill, parented to the viewport so
    // it overlays rows without being clipped by the grid. The
    // view just forwards the click; `MainWindow` owns the
    // proxy-aware scroll and the Follow re-engage.
    mTailPill = new JumpToTailPill(viewport());
    mTailPill->SetArrowDirection(
        mTailEdge == TailEdge::Top ? JumpToTailPill::ArrowDirection::Up : JumpToTailPill::ArrowDirection::Down
    );
    connect(mTailPill, &QToolButton::clicked, this, [this]() { emit jumpToTailRequested(); });
    // Re-anchor on text-driven sizeHint changes (shrinking counts,
    // crossing the "999+" cap) -- `OnRowsInserted` only covers the
    // growth path.
    connect(mTailPill, &JumpToTailPill::contentSizeChanged, this, &LogTableView::PositionTailPill);

    // Event filter on the viewport drives `PositionTailPill` on
    // resize without subclassing the viewport.
    viewport()->installEventFilter(this);
}

void LogTableView::SetTailEdge(TailEdge edge)
{
    // Snapshot before overwriting so the pill-reset gate below can
    // see whether the orientation actually flipped.
    const bool edgeFlipped = (edge != mTailEdge);
    mTailEdge = edge;
    // Re-seed even when the edge didn't change: production callers
    // rely on this to absorb preceding programmatic scrollbar
    // mutations (see the header doc on `SetTailEdge`).
    mAtTailEdge = ComputeAtTailEdge(verticalScrollBar()->value());

    // Mirror onto the pill so the arrow points at the tail and the
    // anchor stays at the matching edge.
    if (mTailPill != nullptr)
    {
        mTailPill->SetArrowDirection(
            edge == TailEdge::Top ? JumpToTailPill::ArrowDirection::Up : JumpToTailPill::ArrowDirection::Down
        );
        PositionTailPill();
    }

    // Drop the pending tally when either the orientation flipped
    // (the count belongs to the old direction) or the re-seed
    // lands us at the new tail (user is current). Gating on
    // `mAtTailEdge` alone would strand a mid-scroll flip with a
    // stale count under the new arrow.
    if (edgeFlipped || mAtTailEdge)
    {
        ResetPendingNewRows();
    }
}

LogTableView::TailEdge LogTableView::GetTailEdge() const noexcept
{
    return mTailEdge;
}

void LogTableView::setModel(QAbstractItemModel *model)
{
    for (const auto &c : mModelConnections)
    {
        QObject::disconnect(c);
    }
    mModelConnections.clear();

    // Drop any anchor from the old model — it's owned by a model that
    // is about to disappear, and `QPersistentModelIndex` against the
    // new model would be a different beast.
    mPreservedAnchor = QPersistentModelIndex();
    mAnchorIsSaved = false;
    // The pending-new-rows tally belongs to the previous model.
    // Drop it before the new model attaches so it can't briefly
    // flash with a stale count if the new model has rows.
    ResetPendingNewRows();

    QTableView::setModel(model);

    if (model == nullptr)
    {
        return;
    }

    // Top-level row insertions and proxy-driven layout changes are
    // the two channels through which a batch reshuffles the table.
    // The save/restore pair preserves the user's reading position.
    mModelConnections.append(
        connect(model, &QAbstractItemModel::rowsAboutToBeInserted, this, &LogTableView::OnRowsAboutToBeInserted)
    );
    mModelConnections.append(connect(model, &QAbstractItemModel::rowsInserted, this, &LogTableView::OnRowsInserted));
    mModelConnections.append(
        connect(model, &QAbstractItemModel::layoutAboutToBeChanged, this, &LogTableView::OnLayoutAboutToBeChanged)
    );
    mModelConnections.append(connect(model, &QAbstractItemModel::layoutChanged, this, &LogTableView::OnLayoutChanged));
    // `modelReset` zeroes the rowcount, so any pending tally is
    // stale. Also covers the `clearAllFilters` -> proxy reset path,
    // which never emits `rowsRemoved`.
    mModelConnections.append(connect(model, &QAbstractItemModel::modelReset, this, &LogTableView::ResetPendingNewRows));

    const auto forgetColumns = [this] { mColumnWidths.Forget(); };
    forgetColumns();
    mModelConnections.append(connect(model, &QAbstractItemModel::modelReset, this, forgetColumns));
    mModelConnections.append(connect(model, &QAbstractItemModel::columnsInserted, this, forgetColumns));
    mModelConnections.append(connect(model, &QAbstractItemModel::columnsRemoved, this, forgetColumns));
    mModelConnections.append(connect(model, &QAbstractItemModel::columnsMoved, this, forgetColumns));
}

void LogTableView::keyPressEvent(QKeyEvent *event)
{
    if (event->matches(QKeySequence::Copy))
    {
        CopySelectedRowsToClipboard();
        return;
    }
    // Not QAbstractItemView::activated, which a double click or a single click can emit as well.
    const bool enter = event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter;
    if (enter && (event->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier && currentIndex().isValid())
    {
        emit detailsRequested(currentIndex());
        event->accept();
        return;
    }
    // Keyboard navigation may synchronously update the scrollbar; mark
    // the next `valueChanged` as user-initiated so it counts as a real
    // scroll away. Cleared on the way out so a non-scrolling key event
    // cannot leak the attribution onto a later programmatic change.
    mNextValueChangeIsUser = true;
    QTableView::keyPressEvent(event);
    mNextValueChangeIsUser = false;
}

void LogTableView::wheelEvent(QWheelEvent *event)
{
    mNextValueChangeIsUser = true;
    QTableView::wheelEvent(event);
    mNextValueChangeIsUser = false;
}

void LogTableView::SetStartPageCondition(std::function<bool()> condition)
{
    mStartPageCondition = std::move(condition);
}

void LogTableView::SetFindMatcher(const FindMatcher &matcher)
{
    mCellDelegate->SetFindMatcher(matcher);
    viewport()->update();
}

void LogTableView::ShowMatch(const QModelIndex &cell, const FindMatcher &matcher)
{
    if (!cell.isValid())
    {
        return;
    }
    // Not scrollTo: it also moves sideways, to the left edge of a cell that is wider than the table.
    const int top = rowViewportPosition(cell.row());
    const int height = rowHeight(cell.row());
    if (top < 0 || top + height > viewport()->height())
    {
        verticalScrollBar()->setValue(verticalScrollBar()->value() + top - ((viewport()->height() - height) / 2));
    }

    QStyleOptionViewItem option;
    initViewItemOption(&option);
    option.rect = visualRect(cell);
    const auto *const delegate = qobject_cast<const LogCellDelegate *>(itemDelegateForIndex(cell));
    const QRect mark = delegate != nullptr ? delegate->FirstMarkRect(option, cell, matcher) : QRect();
    const int width = viewport()->width();
    int distance = 0;
    if (mark.isEmpty())
    {
        // The match is behind the cut off end of the text, so show where the cell starts.
        if (option.rect.left() < 0 || option.rect.left() >= width)
        {
            distance = option.rect.left();
        }
    }
    else
    {
        constexpr int MARGIN = 16;
        if (mark.left() < 0)
        {
            distance = mark.left() - MARGIN;
        }
        else if (mark.right() >= width)
        {
            // Keep the start of a match that is wider than the table.
            distance = std::min(mark.right() - width + 1 + MARGIN, mark.left() - MARGIN);
        }
    }
    if (distance != 0)
    {
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() + distance);
    }
}

void LogTableView::SetCellFont(const QFont &cellFont, bool followsTail, qreal zoom)
{
    if (mCellFont == cellFont)
    {
        return;
    }
    KeepingPlace(followsTail, [this, &cellFont, zoom] {
        mColumnWidths.Scale(LetterWidth(mCellFont.value_or(font())), LetterWidth(cellFont));
        mCellFont = cellFont;
        mZoom = zoom;
        UpdateRowHeight();
    });
}

void LogTableView::SetCompactRows(bool compact, bool followsTail)
{
    if (mCompactRows == compact)
    {
        return;
    }
    KeepingPlace(followsTail, [this, compact] {
        mCompactRows = compact;
        UpdateRowHeight();
    });
}

bool LogTableView::CompactRows() const noexcept
{
    return mCompactRows;
}

void LogTableView::KeepingPlace(bool followsTail, const std::function<void()> &change)
{
    // Higher rows would otherwise move other rows into view, and a live tail away from its newest row.
    // If all rows fit, the table is at both edges, which says nothing about what the user wants to see.
    const bool canScroll = verticalScrollBar()->maximum() > verticalScrollBar()->minimum();
    const bool staysAtTail = mAtTailEdge && (canScroll || followsTail);
    const QPersistentModelIndex top = indexAt(QPoint(0, 0));

    change();
    updateGeometries();

    if (staysAtTail)
    {
        const auto goToTail = [this] {
            QScrollBar *const bar = verticalScrollBar();
            bar->setValue(mTailEdge == TailEdge::Top ? bar->minimum() : bar->maximum());
        };
        goToTail();
        // Wider columns can bring up the horizontal scroll bar a moment later, and it would cover the last row.
        QMetaObject::invokeMethod(this, goToTail, Qt::QueuedConnection);
    }
    else if (top.isValid())
    {
        verticalScrollBar()->setValue(verticalHeader()->sectionPosition(top.row()));
    }
    viewport()->update();
}

QModelIndex LogTableView::FirstShownCell(int row) const
{
    if (model() == nullptr)
    {
        return {};
    }
    const QHeaderView *const header = horizontalHeader();
    for (int position = 0; position < header->count(); ++position)
    {
        if (const int column = header->logicalIndex(position); !header->isSectionHidden(column))
        {
            return model()->index(row, column);
        }
    }
    return model()->index(row, 0);
}

void LogTableView::UpdateRowHeight()
{
    QHeaderView *const rows = verticalHeader();
    if (!mCellFont.has_value() && !mCompactRows)
    {
        rows->setMinimumSectionSize(-1);
        rows->resetDefaultSectionSize();
        return;
    }
    const int letters = QFontMetrics(mCellFont.value_or(font())).height();
    int height = 0;
    if (mCompactRows)
    {
        // The row numbers in the header have their own font, which a small zoom leaves larger than that of the cells.
        height = std::max(letters + COMPACT_ROW_PADDING_PX, rows->fontMetrics().height());
    }
    else
    {
        const int usual = style()->pixelMetric(QStyle::PM_HeaderDefaultSectionSizeVertical, nullptr, rows);
        height = std::max(qRound(usual * mZoom), letters + ROW_PADDING_PX);
    }
    // The header has a lowest height of its own, which can be more than that of a compact row.
    rows->setMinimumSectionSize(height);
    // From now on Qt keeps this height, even if the style changes. So changeEvent calls this again.
    rows->setDefaultSectionSize(height);
}

void LogTableView::initViewItemOption(QStyleOptionViewItem *option) const
{
    QTableView::initViewItemOption(option);
    if (mCellFont.has_value())
    {
        option->font = *mCellFont;
        option->fontMetrics = QFontMetrics(*mCellFont);
    }
}

bool LogTableView::ShowsStartPage() const
{
    if (model() != nullptr && model()->rowCount() > 0)
    {
        return false;
    }
    return !mStartPageCondition || mStartPageCondition();
}

void LogTableView::currentChanged(const QModelIndex &current, const QModelIndex &previous)
{
    QTableView::currentChanged(current, previous);
    for (const QModelIndex &index : {previous, current})
    {
        if (index.isValid())
        {
            viewport()->update(0, rowViewportPosition(index.row()), viewport()->width(), rowHeight(index.row()));
        }
    }
}

void LogTableView::PaintCurrentRowFrame()
{
    const QModelIndex current = currentIndex();
    const int width = horizontalHeader()->length();
    if (!current.isValid() || width <= 0 || isRowHidden(current.row()))
    {
        return;
    }
    // The frame goes around the cells and not around the view, so that it scrolls with them.
    const int offset = horizontalHeader()->offset();
    const int gridWidth = showGrid() ? 1 : 0;
    // The grid line is at the end of a cell, which is the left side if the layout is mirrored.
    const int left = isRightToLeft() ? viewport()->width() - width + offset + gridWidth : -offset;
    const QRect row(left, rowViewportPosition(current.row()), width - gridWidth, rowHeight(current.row()) - gridWidth);
    QPainter painter(viewport());
    // Contrasts multiply, so the frame stands out from the selection as well as from the rows around it.
    const QColor surface = palette().color(QPalette::Base);
    const QColor selection = palette().color(QPalette::Active, QPalette::Highlight);
    const double contrast = ThemeControl::SHAPE_CONTRAST * ThemeControl::ContrastRatio(selection, surface);
    painter.setPen(ThemeControl::WithContrast(selection, surface, contrast));
    painter.drawRect(row.adjusted(0, 0, -1, -1));
}

void LogTableView::paintEvent(QPaintEvent *event)
{
    QTableView::paintEvent(event);
    PaintCurrentRowFrame();
}

bool LogTableView::ComputeAtTailEdge(int value) const
{
    const QScrollBar *bar = verticalScrollBar();
    if (mTailEdge == TailEdge::Bottom)
    {
        return value >= bar->maximum();
    }
    return value <= bar->minimum();
}

void LogTableView::OnVerticalScrollValueChanged(int value)
{
    // Always consume the flag: a stale `true` from an action that did
    // not actually move the slider must not leak onto a later
    // programmatic change.
    const bool wasUser = mNextValueChangeIsUser;
    mNextValueChangeIsUser = false;

    const bool atTailEdge = ComputeAtTailEdge(value);
    if (atTailEdge == mAtTailEdge)
    {
        return;
    }
    mAtTailEdge = atTailEdge;
    // Any tail-edge landing (user or programmatic) drops the
    // pending count so the pill disappears once the user is
    // caught up. The `wasUser` gate below still guards the
    // user-edge signals so Follow newest doesn't false-toggle.
    if (atTailEdge)
    {
        ResetPendingNewRows();
    }
    if (!wasUser)
    {
        // Programmatic / layout-driven change: refresh the flag (above)
        // so the *next* user transition edge-triggers, but stay silent.
        return;
    }
    if (atTailEdge)
    {
        emit userScrolledToTail();
    }
    else
    {
        emit userScrolledAwayFromTail();
    }
}

void LogTableView::OnVerticalScrollRangeChanged(int /*min*/, int /*max*/)
{
    // Refresh `mAtTailEdge` on range changes without emitting
    // user-scroll signals (a layout change is not a user scroll;
    // we must not toggle Follow newest as a side effect of rows
    // arriving).
    const int value = verticalScrollBar()->value();
    const bool atTailEdge = ComputeAtTailEdge(value);
    if (atTailEdge == mAtTailEdge)
    {
        return;
    }
    mAtTailEdge = atTailEdge;
    if (atTailEdge)
    {
        // Drifted into the tail because rows removed shrank the
        // range past `value`. Clear so the pill matches.
        ResetPendingNewRows();
    }
    // Transition off tail: don't reset, don't emit. The next
    // `rowsInserted` will increment from zero -- we accept losing
    // the in-flight batch's count since we cannot attribute its
    // rows after the fact.
}

void LogTableView::OnRowsAboutToBeInserted(const QModelIndex &parent, int /*first*/, int /*last*/)
{
    if (parent.isValid())
    {
        return;
    }
    SaveAnchorIfShouldPreserve();
}

void LogTableView::OnRowsInserted(const QModelIndex &parent, int first, int last)
{
    if (parent.isValid())
    {
        return;
    }
    RestoreAnchorIfSaved();

    // Add the batch to the pill counter when the user is scrolled
    // away and Follow newest is off. The slot is wired to the
    // outermost proxy, so `batch` already excludes filtered rows --
    // matching the user's mental model of "rows you missed since
    // you scrolled away".
    if (mAtTailEdge || mPendingNewRowsSuppressed || mTailPill == nullptr)
    {
        return;
    }
    const int batch = (last >= first) ? (last - first + 1) : 0;
    if (batch <= 0)
    {
        return;
    }
    mPendingNewRows += batch;
    mTailPill->SetCount(mPendingNewRows);
    // Direct reposition for the common "count grew" path; the
    // `contentSizeChanged` signal covers the same path too.
    PositionTailPill();
}

void LogTableView::OnLayoutAboutToBeChanged()
{
    SaveAnchorIfShouldPreserve();
}

void LogTableView::OnLayoutChanged()
{
    RestoreAnchorIfSaved();
}

void LogTableView::SaveAnchorIfShouldPreserve()
{
    mAnchorIsSaved = false;
    mPreservedAnchor = QPersistentModelIndex();

    // Only preserve in newest-first mode while the user is reading
    // older content. The default bottom-tail orientation keeps the
    // view stable on its own, and at the tail edge the user wants
    // either auto-scroll or the natural slide-in.
    if (mTailEdge != TailEdge::Top || mAtTailEdge)
    {
        return;
    }

    const QAbstractItemModel *m = model();
    if (m == nullptr || m->rowCount() == 0)
    {
        return;
    }

    // `(0, 1)` lands inside the first painted row even when its top
    // is flush with the viewport boundary.
    const QModelIndex top = indexAt(QPoint(0, 1));
    if (!top.isValid())
    {
        return;
    }

    const QRect rect = visualRect(top);
    mPreservedAnchor = QPersistentModelIndex(top);
    mPreservedAnchorOffsetPx = rect.top();
    mAnchorIsSaved = true;
}

void LogTableView::RestoreAnchorIfSaved()
{
    if (!mAnchorIsSaved)
    {
        return;
    }
    const QPersistentModelIndex anchor = mPreservedAnchor;
    const int targetOffsetPx = mPreservedAnchorOffsetPx;
    mAnchorIsSaved = false;
    mPreservedAnchor = QPersistentModelIndex();

    if (!anchor.isValid())
    {
        return;
    }

    const QRect rect = visualRect(anchor);
    const int delta = rect.top() - targetOffsetPx;
    if (delta == 0)
    {
        return;
    }

    QScrollBar *vbar = verticalScrollBar();
    // `mNextValueChangeIsUser` stays false here, so this `setValue`
    // is treated as programmatic by `OnVerticalScrollValueChanged`.
    vbar->setValue(vbar->value() + delta);
}

void LogTableView::PositionTailPill()
{
    if (mTailPill == nullptr)
    {
        return;
    }
    const QWidget *vp = viewport();
    if (vp == nullptr)
    {
        return;
    }
    // `adjustSize` first so we use the current sizeHint; an early
    // call (pre-`show`) would otherwise place the pill against a
    // 0x0 size and overshoot later.
    mTailPill->adjustSize();
    const QSize pillSize = mTailPill->size();
    const QRect vpRect = vp->rect();
    // Centre horizontally, clamped so a viewport narrower than the
    // pill keeps the click target fully visible (degraded but not
    // broken).
    const int rawX = vpRect.left() + ((vpRect.width() - pillSize.width()) / 2);
    const int maxX = vpRect.right() - pillSize.width() + 1;
    const int x = std::max(vpRect.left(), std::min(rawX, maxX));
    int y = 0;
    if (mTailEdge == TailEdge::Bottom)
    {
        y = vpRect.bottom() - pillSize.height() - PILL_VIEWPORT_MARGIN_PX;
    }
    else
    {
        y = vpRect.top() + PILL_VIEWPORT_MARGIN_PX;
    }
    mTailPill->move(x, y);
    mTailPill->raise();
}

void LogTableView::SetPendingNewRowsSuppressed(bool suppressed)
{
    if (suppressed == mPendingNewRowsSuppressed)
    {
        return;
    }
    mPendingNewRowsSuppressed = suppressed;
    // Engaging suppression also drops the pending tally:
    // toggling Follow newest back on counts as an acknowledgement
    // of whatever announcement was showing, so the pill should
    // clear immediately rather than freeze until the next
    // at-tail landing.
    if (suppressed)
    {
        ResetPendingNewRows();
    }
}

void LogTableView::AcknowledgePendingNewRows()
{
    ResetPendingNewRows();
}

void LogTableView::ResetPendingNewRows()
{
    // `isHidden()` instead of `!isVisible()`: under the offscreen
    // QPA used in CI tests, `isVisible()` is always false even for
    // a logically-shown pill, so it would mask the redundant-work
    // guard. `SetCount(0)` is idempotent regardless.
    if (mPendingNewRows == 0 && (mTailPill == nullptr || mTailPill->isHidden()))
    {
        return;
    }
    mPendingNewRows = 0;
    if (mTailPill != nullptr)
    {
        mTailPill->SetCount(0);
    }
}

bool LogTableView::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == viewport() && event != nullptr && event->type() == QEvent::Resize)
    {
        // Re-place the pill on every viewport resize. We fall
        // through to the base class so scroll-area maths and
        // header sizing still run.
        PositionTailPill();
    }
    return QTableView::eventFilter(watched, event);
}

void LogTableView::AttachOverviewRail(QWidget *rail)
{
    if (mOverviewRail == rail)
    {
        return;
    }
    // Detach the old rail without deleting it — ownership stays
    // with the caller. Reparent to nullptr so a later attach
    // against a different view is legal.
    if (mOverviewRail != nullptr)
    {
        mOverviewRail->hide();
        mOverviewRail->setParent(nullptr);
    }
    mOverviewRail = rail;
    if (rail == nullptr)
    {
        mReservedRightMargin = 0;
        updateGeometries();
        return;
    }
    rail->setParent(this);
    // Cache the rail width so `updateGeometries` doesn't re-query
    // `sizeHint` on every pass. `QAbstractScrollArea` already
    // reserves `PM_ScrollBarExtent` for the scrollbar, so this
    // margin is *just* the rail width.
    mReservedRightMargin = ResolvedRailWidth(rail);
    rail->show();
    updateGeometries();
}

int LogTableView::ResolvedRailWidth(const QWidget *rail)
{
    if (rail == nullptr)
    {
        return 0;
    }
    const int hint = rail->sizeHint().width();
    if (hint > 0)
    {
        return hint;
    }
    const int minHint = rail->minimumSizeHint().width();
    if (minHint > 0)
    {
        return minHint;
    }
    return std::max(0, rail->width());
}

void LogTableView::RefreshOverviewRailMargin()
{
    if (mOverviewRail == nullptr)
    {
        return;
    }
    const int fresh = ResolvedRailWidth(mOverviewRail);
    if (fresh == mReservedRightMargin)
    {
        // Width unchanged; reposition only, skip the margin rewrite.
        UpdateOverviewRailGeometry();
        return;
    }
    mReservedRightMargin = fresh;
    updateGeometries();
}

void LogTableView::resizeEvent(QResizeEvent *event)
{
    QTableView::resizeEvent(event);
    UpdateOverviewRailGeometry();
}

void LogTableView::updateGeometries()
{
    // `QTableView::updateGeometries` unconditionally resets the
    // right margin to zero, so we re-apply ours after the base.
    QTableView::updateGeometries();

    if (mReservedRightMargin > 0)
    {
        const QMargins current = viewportMargins();
        if (current.right() != mReservedRightMargin)
        {
            // `setViewportMargins` fires a viewport `Resize` that
            // would re-enter `updateGeometries` and wipe our
            // margin. `viewportEvent()` swallows that resize
            // during the flag window so the layout settles in
            // one pass.
            mApplyingRailMargin = true;
            setViewportMargins(current.left(), current.top(), mReservedRightMargin, current.bottom());
            mApplyingRailMargin = false;
            // Re-position the horizontal header against the
            // shrunken viewport; the base captured its width
            // against the pre-shrink rect.
            if (QHeaderView *hh = horizontalHeader(); hh != nullptr)
            {
                const QRect vg = viewport()->geometry();
                hh->setGeometry(vg.left(), hh->y(), vg.width(), hh->height());
            }
        }
    }

    UpdateOverviewRailGeometry();
}

bool LogTableView::viewportEvent(QEvent *event)
{
    // Swallow the viewport `Resize` triggered by our own
    // `setViewportMargins()` — otherwise it would re-enter
    // `updateGeometries()` and wipe the margin.
    if (mApplyingRailMargin && event != nullptr && event->type() == QEvent::Resize)
    {
        return true;
    }
    return QTableView::viewportEvent(event);
}

void LogTableView::changeEvent(QEvent *event)
{
    QTableView::changeEvent(event);
    if (event != nullptr && (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange))
    {
        UpdateRowHeight();
    }
    if (event == nullptr || mOverviewRail == nullptr)
    {
        return;
    }
    // Refresh the reserved margin on events that can change the
    // rail's DPI-fluent width. `ScreenChangeInternal` is a private
    // Qt enum used as a DPR-change proxy; once Qt 6.6+ becomes the
    // minimum, replace with the public `DevicePixelRatioChange`.
    switch (event->type())
    {
    case QEvent::StyleChange:
    case QEvent::PaletteChange:
    case QEvent::FontChange:
    case QEvent::ApplicationFontChange:
    case QEvent::ScreenChangeInternal:
    {
        const int freshRailWidth = ResolvedRailWidth(mOverviewRail);
        if (freshRailWidth != mReservedRightMargin)
        {
            mReservedRightMargin = freshRailWidth;
        }
        updateGeometries();
        break;
    }
    default:
        break;
    }
}

void LogTableView::UpdateOverviewRailGeometry()
{
    if (mOverviewRail == nullptr)
    {
        // `mOverviewRail` is a `QPointer` and can be silently
        // cleared if the rail was destroyed outside
        // `AttachOverviewRail(nullptr)`. Reclaim the margin so the
        // viewport doesn't keep a phantom gap on the right edge.
        if (mReservedRightMargin > 0)
        {
            mReservedRightMargin = 0;
            const QMargins m = viewportMargins();
            setViewportMargins(m.left(), m.top(), 0, m.bottom());
        }
        return;
    }
    const QWidget *vp = viewport();
    if (vp == nullptr)
    {
        return;
    }
    // Rail sits immediately to the right of the viewport, spanning
    // from Y=0 (level with the horizontal header) to the bottom of
    // the viewport. The strip past the rail is Qt's auto-placed
    // vertical scrollbar (`PM_ScrollBarExtent`, reserved
    // independently of viewport margins).
    const QRect vpGeom = vp->geometry();
    const int width = mReservedRightMargin;
    if (width <= 0)
    {
        return;
    }
    mOverviewRail->setGeometry(vpGeom.right() + 1, 0, width, vpGeom.bottom() + 1);
    mOverviewRail->raise();
}

void LogTableView::CopySelectedRowsToClipboard()
{
    const QModelIndexList selectedRows = this->selectionModel()->selectedRows();
    if (selectedRows.isEmpty())
    {
        return;
    }

    // Keep each record on one clipboard line when copying multiple
    // rows. Escape backslashes first so generated escapes remain
    // distinguishable; single-row copies remain verbatim.
    const bool multiRow = selectedRows.size() > 1;

    QString text;
    for (const QModelIndex &rowIndex : selectedRows)
    {
        const QVariant modelData = this->model()->data(rowIndex, LogModelItemDataRole::CopyLine);
        QString rowText = modelData.toString();
        if (multiRow)
        {
            rowText.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
            rowText.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
            rowText.replace(QLatin1Char('\r'), QStringLiteral("\\r"));
        }
        text += rowText + QLatin1Char('\n');
    }
    if (!text.isEmpty())
    {
        text.chop(1);
    }

    QClipboard *clipboard = QApplication::clipboard();
    clipboard->setText(text);
}

void LogTableView::SetAnchorManager(AnchorManager *anchors) noexcept
{
    mAnchors = anchors;
}

std::vector<AnchorManager::Key> LogTableView::AnchorKeysForSelection() const
{
    std::vector<AnchorManager::Key> out;
    if (selectionModel() == nullptr || model() == nullptr)
    {
        return out;
    }
    const QModelIndexList selected = selectionModel()->selectedRows();
    if (selected.isEmpty())
    {
        return out;
    }

    // Walk the proxy chain down to the source `LogModel` so we can
    // ask for anchor keys.
    QAbstractItemModel *current = model();
    QModelIndexList resolvedIndices = selected;
    while (auto *proxy = qobject_cast<QAbstractProxyModel *>(current))
    {
        for (QModelIndex &idx : resolvedIndices)
        {
            idx = proxy->mapToSource(idx);
        }
        current = proxy->sourceModel();
        if (current == nullptr)
        {
            return out;
        }
    }
    const auto *logModel = qobject_cast<const LogModel *>(current);
    if (logModel == nullptr)
    {
        return out;
    }

    out.reserve(static_cast<std::size_t>(resolvedIndices.size()));
    for (const QModelIndex &sourceIndex : resolvedIndices)
    {
        if (!sourceIndex.isValid())
        {
            continue;
        }
        if (auto key = logModel->Anchors().KeyOf(sourceIndex.row()); key.has_value())
        {
            out.push_back(std::move(*key));
        }
    }
    return out;
}

void LogTableView::AnchorSelection(int colorIndex)
{
    if (mAnchors == nullptr || colorIndex < 0)
    {
        return;
    }
    const auto keys = AnchorKeysForSelection();
    if (keys.empty())
    {
        return;
    }
    // The bulk API routes signals based on actual mutation count.
    mAnchors->SetAnchors(keys, static_cast<uint8_t>(colorIndex));
}
