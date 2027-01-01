#include "views/log_table_view.hpp"

#include "models/anchor_manager.hpp"
#include "theme/color_math.hpp"
#include "views/jump_to_tail_pill.hpp"
#include "views/log_cell_delegate.hpp"
#include "views/log_header_view.hpp"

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

namespace logapp
{

namespace
{
/** The space between the button with the count of new rows and the edge of the viewport. */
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

LogTableView::LogTableView(QWidget *parent)
    : QTableView(parent)
{
    setAcceptDrops(true);

    // The view owns its headers and deletes the default one.
    setHorizontalHeader(new LogHeaderView(Qt::Horizontal, this));
    mCellDelegate = new LogCellDelegate(this);
    setItemDelegate(mCellDelegate);
    // Rows are one line high, so a text that is too long ends at the edge of the cell and not after a word.
    setWordWrap(false);

    const QScrollBar *vbar = verticalScrollBar();

    // Only a scroll by the user may stop Follow Newest, so each change is checked for who caused it.
    connect(vbar, &QAbstractSlider::valueChanged, this, &LogTableView::OnVerticalScrollValueChanged);

    // Added rows change the range without changing the value.
    connect(vbar, &QAbstractSlider::rangeChanged, this, &LogTableView::OnVerticalScrollRangeChanged);

    // Qt emits this for every action of the user on the scroll bar, before the value changes.
    connect(vbar, &QAbstractSlider::actionTriggered, this, [this](int) { mNextValueChangeIsUser = true; });

    // The button lies over the rows. A click on it is passed on, and the window scrolls and follows again.
    mTailPill = new JumpToTailPill(viewport());
    mTailPill->SetArrowDirection(
        mTailEdge == TailEdge::Top ? JumpToTailPill::ArrowDirection::Up : JumpToTailPill::ArrowDirection::Down
    );
    connect(mTailPill, &QToolButton::clicked, this, [this]() { emit jumpToTailRequested(); });
    // The text can change its width without new rows.
    connect(mTailPill, &JumpToTailPill::contentSizeChanged, this, &LogTableView::PositionTailPill);

    // The button follows the size of the viewport.
    viewport()->installEventFilter(this);
}

void LogTableView::SetTailEdge(TailEdge edge)
{
    // A new end makes the count of new rows wrong.
    const bool edgeFlipped = (edge != mTailEdge);
    mTailEdge = edge;
    // Also for the same end, so that an earlier scroll by the program is taken over.
    mAtTailEdge = ComputeAtTailEdge(verticalScrollBar()->value());

    // The arrow of the button points to the newest rows.
    if (mTailPill != nullptr)
    {
        mTailPill->SetArrowDirection(
            edge == TailEdge::Top ? JumpToTailPill::ArrowDirection::Up : JumpToTailPill::ArrowDirection::Down
        );
        PositionTailPill();
    }

    // The count belongs to the old end, or the view is at the new rows now.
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

    // The saved row belongs to the old model.
    mPreservedAnchor = QPersistentModelIndex();
    mAnchorIsSaved = false;
    // So does the count of new rows.
    ResetPendingNewRows();

    QTableView::setModel(model);

    if (model == nullptr)
    {
        return;
    }

    // Keep the place of the reader while rows are added or the proxy sorts them again.
    mModelConnections.append(
        connect(model, &QAbstractItemModel::rowsAboutToBeInserted, this, &LogTableView::OnRowsAboutToBeInserted)
    );
    mModelConnections.append(connect(model, &QAbstractItemModel::rowsInserted, this, &LogTableView::OnRowsInserted));
    mModelConnections.append(
        connect(model, &QAbstractItemModel::layoutAboutToBeChanged, this, &LogTableView::OnLayoutAboutToBeChanged)
    );
    mModelConnections.append(connect(model, &QAbstractItemModel::layoutChanged, this, &LogTableView::OnLayoutChanged));
    // A reset, such as when all filters are cleared, starts over without removing rows.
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
    // A key can scroll the table. The flag is cleared again, so that a key that does not scroll leaves no trace.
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
    const double contrast = SHAPE_CONTRAST * ContrastRatio(selection, surface);
    painter.setPen(WithContrast(selection, surface, contrast));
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
    // Used up even if the action did not move the slider.
    const bool wasUser = mNextValueChangeIsUser;
    mNextValueChangeIsUser = false;

    const bool atTailEdge = ComputeAtTailEdge(value);
    if (atTailEdge == mAtTailEdge)
    {
        return;
    }
    mAtTailEdge = atTailEdge;
    // At the newest rows there is nothing left to count.
    if (atTailEdge)
    {
        ResetPendingNewRows();
    }
    if (!wasUser)
    {
        // A scroll by the program only updates mAtTailEdge.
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
    // New rows change the range. That is no scroll of the user, so it must not turn Follow Newest on or off.
    const int value = verticalScrollBar()->value();
    const bool atTailEdge = ComputeAtTailEdge(value);
    if (atTailEdge == mAtTailEdge)
    {
        return;
    }
    mAtTailEdge = atTailEdge;
    if (atTailEdge)
    {
        // Rows were removed, and the view is at the newest rows now.
        ResetPendingNewRows();
    }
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

    // The model is the outermost proxy, so rows that the filter hides are not counted.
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
    // The width of the button may have grown.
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

    // Only needed when the newest rows are first and the user reads older ones.
    if (mTailEdge != TailEdge::Top || mAtTailEdge)
    {
        return;
    }

    const QAbstractItemModel *m = model();
    if (m == nullptr || m->rowCount() == 0)
    {
        return;
    }

    // A point just inside the first row.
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
    // This scroll is by the program.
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
    // adjustSize first, because the button has no size before it is shown for the first time.
    mTailPill->adjustSize();
    const QSize pillSize = mTailPill->size();
    const QRect vpRect = vp->rect();
    // In the middle, and within the viewport if it is narrower than the button.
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
    // Following again also clears the count.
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
    // Not isVisible, which is false on the offscreen platform of the tests even for a shown button.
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
        // Place the button again, and let the base class resize too.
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
    // Taken off without deleting it.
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
    // The scroll bar has its own room, so the margin is only as wide as the rail.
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
        // Only the position changed.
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
    // The base class sets the right margin to 0, so reserve it again.
    QTableView::updateGeometries();

    if (mReservedRightMargin > 0)
    {
        const QMargins current = viewportMargins();
        if (current.right() != mReservedRightMargin)
        {
            // Setting the margin resizes the viewport, which would call this again.
            mApplyingRailMargin = true;
            setViewportMargins(current.left(), current.top(), mReservedRightMargin, current.bottom());
            mApplyingRailMargin = false;
            // The header was sized before the margin was there.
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
    // The resize that setting the margin causes is ignored, see updateGeometries.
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
    // A change of the style or the screen can change the width of the rail. ScreenChangeInternal stands for a change of
    // the pixel ratio.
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
        // The rail was deleted, so give up its margin.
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
    // Right of the viewport, from the top of the header to the bottom of the viewport. The scroll bar comes after it.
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

    // With several rows, line breaks within a record are escaped, so that each stays on one line. Backslashes are
    // escaped too. One row is copied as it is.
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

    // The keys come from the LogModel under the proxies.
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
    // Emits only for what changed.
    mAnchors->SetAnchors(keys, static_cast<uint8_t>(colorIndex));
}

} // namespace logapp
