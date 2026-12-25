/**
 * @brief Item delegate of the log table that measures cells as if they were bold.
 *
 * Columns are fitted when a log is loaded, from the first rows only. A theme or a highlight rule can make any row bold
 * later, and bold text can be wider. Without spare room such a row would lose the end of its timestamp. Painting is the
 * plain Qt one.
 *
 * LogTableView installs it for every column, and LevelCellDelegate builds on it for the level column.
 */
#pragma once

#include <QStyledItemDelegate>

class LogCellDelegate : public QStyledItemDelegate
{
    Q_OBJECT

public:
    using QStyledItemDelegate::QStyledItemDelegate;

    /**
     * @brief Returns the size the cell needs in bold, whether it is bold now or not.
     */
    [[nodiscard]] QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};
