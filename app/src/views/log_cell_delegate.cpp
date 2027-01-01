#include "views/log_cell_delegate.hpp"

#include "models/log_model.hpp"
#include "theme/color_math.hpp"
#include "views/log_table_view.hpp"

#include <QApplication>
#include <QBrush>
#include <QFontMetrics>
#include <QModelIndex>
#include <QPainter>
#include <QPalette>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QRegion>
#include <QSize>
#include <QString>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTextLayout>
#include <QTextLine>
#include <QTextOption>
#include <QVariant>
#include <QWidget>
#include <QtMath>

#include <algorithm>
#include <optional>

namespace logapp
{

namespace
{

constexpr int ANCHOR_STRIP_PX = 4;

const QStyle *StyleOf(const QStyleOptionViewItem &option)
{
    return option.widget != nullptr ? option.widget->style() : QApplication::style();
}

} // namespace

void LogCellDelegate::SetFindMatcher(const FindMatcher &matcher)
{
    mMatcher = matcher;
}

void LogCellDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    QStyledItemDelegate::paint(painter, option, index);
    PaintFindMarks(painter, option, index);
    PaintAnchorStrip(painter, option, index);
}

void LogCellDelegate::PaintAnchorStrip(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index)
{
    const auto *const table = qobject_cast<const LogTableView *>(option.widget);
    if (table == nullptr || table->FirstShownCell(index.row()).column() != index.column())
    {
        return;
    }
    const QVariant color = index.data(LogModelItemDataRole::AnchorBrushRole);
    if (!color.isValid())
    {
        return;
    }
    const QRect strip(option.rect.topLeft(), QSize(ANCHOR_STRIP_PX, option.rect.height()));
    painter->fillRect(QStyle::visualRect(option.direction, option.rect, strip), color.value<QBrush>());
}

void LogCellDelegate::PaintFindMarks(
    QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index
) const
{
    if (mMatcher.IsEmpty())
    {
        return;
    }
    QStyleOptionViewItem cell = option;
    initStyleOption(&cell, index);
    const std::vector<QRect> marks = FindMarks(cell, mMatcher);
    if (marks.empty())
    {
        return;
    }

    const auto [background, text] = MatchColorsFor(cell.palette.color(QPalette::Base));
    painter->save();
    QRegion marked;
    for (const QRect &mark : marks)
    {
        painter->fillRect(mark, background);
        marked += mark;
    }
    // The style draws the whole text once more in another color, and only the marked parts of it are kept. So the
    // letters stay exactly where they are.
    painter->setClipRegion(marked, Qt::IntersectClip);
    cell.backgroundBrush = QBrush();
    cell.state &= ~(QStyle::State_Selected | QStyle::State_HasFocus | QStyle::State_MouseOver);
    cell.palette.setColor(QPalette::Text, text);
    StyleOf(cell)->drawControl(QStyle::CE_ItemViewItem, &cell, painter, cell.widget);
    painter->restore();
}

QRect LogCellDelegate::FirstMarkRect(
    QStyleOptionViewItem option, const QModelIndex &index, const FindMatcher &matcher
) const
{
    initStyleOption(&option, index);
    const std::vector<QRect> marks = FindMarks(option, matcher);
    return marks.empty() ? QRect() : marks.front();
}

std::vector<QRect> LogCellDelegate::FindMarks(const QStyleOptionViewItem &cell, const FindMatcher &matcher)
{
    std::optional<FindMatcher::Span> match = matcher.FirstMatch(cell.text);
    if (!match.has_value())
    {
        return {};
    }

    // From here on, this follows what QCommonStyle does to place the text.
    const QStyle *const style = StyleOf(cell);
    const int margin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, cell.widget) + 1;
    const QRect area =
        style->subElementRect(QStyle::SE_ItemViewItemText, &cell, cell.widget).adjusted(margin, 0, -margin, 0);

    QTextOption option(QStyle::visualAlignment(cell.direction, cell.displayAlignment));
    option.setTextDirection(cell.direction);
    option.setWrapMode(QTextOption::ManualWrap);
    QTextLayout layout(cell.text, cell.font);
    const auto placeLine = [&layout, &option, &area] {
        layout.setTextOption(option);
        layout.beginLayout();
        QTextLine line = layout.createLine();
        line.setLineWidth(area.width());
        layout.endLayout();
        return line;
    };
    QTextLine line = placeLine();
    qsizetype shown = cell.text.size();
    if (line.naturalTextWidth() > area.width())
    {
        const QString cut = QFontMetrics(cell.font).elidedText(cell.text, Qt::ElideRight, area.width());
        // The last character stands for the text that is cut off.
        shown = std::max<qsizetype>(cut.size() - 1, 0);
        layout.setText(cut);
        line = placeLine();
    }

    const QSize textSize(area.width(), qCeil(line.height()));
    const QRect lineArea = QStyle::alignedRect(cell.direction, cell.displayAlignment, textSize, area);
    std::vector<QRect> marks;
    while (match.has_value() && match->start < shown)
    {
        const qsizetype end = match->start + match->length;
        const qreal from = line.cursorToX(static_cast<int>(match->start));
        const qreal to = line.cursorToX(static_cast<int>(std::min(end, shown)));
        const QRect mark =
            QRectF(QPointF(area.x() + from, lineArea.top()), QPointF(area.x() + to, lineArea.bottom() + 1))
                .normalized()
                .toRect()
                .intersected(cell.rect);
        if (!mark.isEmpty())
        {
            marks.push_back(mark);
        }
        // An expression can match without any text, and then the search has to go on after the next letter.
        match = matcher.FirstMatch(cell.text, std::max(end, match->start + 1));
    }
    return marks;
}

QSize LogCellDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    QStyleOptionViewItem bold = option;
    initStyleOption(&bold, index);
    bold.font.setBold(true);
    bold.fontMetrics = QFontMetrics(bold.font);
    return StyleOf(option)->sizeFromContents(QStyle::CT_ItemViewItem, &bold, QSize(), option.widget);
}

} // namespace logapp
