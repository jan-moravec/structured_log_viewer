/**
 * @brief Item delegate of the log table. It marks the text that a search found, shows the anchor of a selected row, and
 * measures cells as if they were bold.
 *
 * The find bar selects the row of a match, and the marks show where in the row the match is. FindController gives the
 * search to LogTableView, which passes it on to this delegate. Only the cells that are painted are searched.
 *
 * The selection hides the color of an anchored row. So the first visible cell of such a row has a strip in the color of
 * the anchor, which is drawn on top of the selection.
 *
 * Columns are fitted when a log is loaded, from the first rows only. A theme or a highlight rule can make any row bold
 * later, and bold text can be wider. Without spare room such a row would lose the end of its timestamp.
 *
 * LogTableView installs it for every column, and LevelCellDelegate builds on it for the level column.
 */
#pragma once

#include "models/find_matcher.hpp"

#include <QRect>
#include <QStyledItemDelegate>

#include <vector>

namespace logapp
{

/** @brief Paints and measures the cells of the log table. */
class LogCellDelegate : public QStyledItemDelegate
{
    Q_OBJECT

public:
    using QStyledItemDelegate::QStyledItemDelegate;

    /** @brief Marks what a search finds from the next painting on. A matcher without a search removes the marks. */
    void SetFindMatcher(const FindMatcher &matcher);

    /**
     * @brief Returns where the first match of a search is in a cell, or an empty rectangle if none can be seen.
     *
     * The option must have the rectangle of the cell. A match in the part of the text that is cut off is not seen.
     */
    [[nodiscard]] QRect FirstMarkRect(
        QStyleOptionViewItem option, const QModelIndex &index, const FindMatcher &matcher
    ) const;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;

    /** @brief Returns the size the cell needs in bold, whether it is bold now or not. */
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;

protected:
    /** @brief Draws the strip of an anchored row if this is the first visible cell of the row in a LogTableView. */
    static void PaintAnchorStrip(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index);

private:
    void PaintFindMarks(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const;

    /** @brief Returns where the matches are in a cell. A match in the part of the text that is cut off is left out. */
    [[nodiscard]] static std::vector<QRect> FindMarks(const QStyleOptionViewItem &cell, const FindMatcher &matcher);

    FindMatcher mMatcher;
};

} // namespace logapp
