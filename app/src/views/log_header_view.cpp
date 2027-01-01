#include "views/log_header_view.hpp"

#include "models/log_model.hpp"

#include <QFont>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QString>
#include <QStyle>

#include <algorithm>
#include <cstddef>

namespace logapp
{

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

} // namespace logapp
