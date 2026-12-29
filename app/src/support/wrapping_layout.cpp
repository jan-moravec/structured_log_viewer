#include "support/wrapping_layout.hpp"

#include <QMargins>
#include <QPoint>
#include <QStyle>
#include <QWidget>

#include <algorithm>

namespace logapp
{

WrappingLayout::WrappingLayout(QWidget *parent)
    : QLayout(parent)
{
}

WrappingLayout::~WrappingLayout()
{
    qDeleteAll(mItems);
}

void WrappingLayout::addItem(QLayoutItem *item)
{
    mItems.append(item);
}

int WrappingLayout::count() const
{
    return static_cast<int>(mItems.size());
}

QLayoutItem *WrappingLayout::itemAt(int index) const
{
    return mItems.value(index);
}

QLayoutItem *WrappingLayout::takeAt(int index)
{
    return index >= 0 && index < count() ? mItems.takeAt(index) : nullptr;
}

Qt::Orientations WrappingLayout::expandingDirections() const
{
    return {};
}

bool WrappingLayout::hasHeightForWidth() const
{
    return true;
}

int WrappingLayout::heightForWidth(int width) const
{
    return Arrange(QRect(0, 0, width, 0), /*move=*/false);
}

QSize WrappingLayout::minimumSize() const
{
    QSize size;
    for (const QLayoutItem *const item : mItems)
    {
        if (!item->isEmpty())
        {
            size = size.expandedTo(item->sizeHint());
        }
    }
    return size.grownBy(contentsMargins());
}

QSize WrappingLayout::sizeHint() const
{
    QSize size;
    for (const QLayoutItem *const item : mItems)
    {
        if (!item->isEmpty())
        {
            const QSize wanted = item->sizeHint();
            const int gap = size.width() > 0 ? spacing() : 0;
            size = QSize(size.width() + gap + wanted.width(), std::max(size.height(), wanted.height()));
        }
    }
    return size.grownBy(contentsMargins());
}

void WrappingLayout::setGeometry(const QRect &area)
{
    QLayout::setGeometry(area);
    Arrange(area, /*move=*/true);
}

int WrappingLayout::Arrange(const QRect &area, bool move) const
{
    const QRect inner = area.marginsRemoved(contentsMargins());
    const Qt::LayoutDirection direction =
        parentWidget() != nullptr ? parentWidget()->layoutDirection() : Qt::LeftToRight;
    int left = inner.left();
    int top = inner.top();
    int rowHeight = 0;
    for (QLayoutItem *const item : mItems)
    {
        if (item->isEmpty())
        {
            continue;
        }
        const QSize size = item->sizeHint();
        if (rowHeight > 0 && left + size.width() > inner.left() + inner.width())
        {
            left = inner.left();
            top += rowHeight + spacing();
            rowHeight = 0;
        }
        if (move)
        {
            item->setGeometry(QStyle::visualRect(direction, inner, QRect(QPoint(left, top), size)));
        }
        left += size.width() + spacing();
        rowHeight = std::max(rowHeight, size.height());
    }
    return top + rowHeight - area.top() + contentsMargins().bottom();
}

} // namespace logapp
