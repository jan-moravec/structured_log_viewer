#include "views/log_cell_delegate.hpp"

#include <QApplication>
#include <QFontMetrics>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QWidget>

QSize LogCellDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    QStyleOptionViewItem bold = option;
    initStyleOption(&bold, index);
    bold.font.setBold(true);
    bold.fontMetrics = QFontMetrics(bold.font);
    const QStyle *style = option.widget != nullptr ? option.widget->style() : QApplication::style();
    return style->sizeFromContents(QStyle::CT_ItemViewItem, &bold, QSize(), option.widget);
}
