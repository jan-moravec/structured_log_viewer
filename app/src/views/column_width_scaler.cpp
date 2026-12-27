#include "views/column_width_scaler.hpp"

#include <QHeaderView>
#include <QStyle>
#include <QTableView>
#include <QtMath>

#include <algorithm>

ColumnWidthScaler::ColumnWidthScaler(QTableView *table)
    : mTable(table)
{
}

void ColumnWidthScaler::Scale(qreal oldLetterWidth, qreal newLetterWidth)
{
    if (oldLetterWidth <= 0 || newLetterWidth <= 0)
    {
        return;
    }
    QHeaderView *const header = mTable->horizontalHeader();
    int last = header->count() - 1;
    while (last >= 0 && header->isSectionHidden(header->logicalIndex(last)))
    {
        --last;
    }
    // The space beside the text does not grow with the letters.
    const int margins = 2 * (mTable->style()->pixelMetric(QStyle::PM_FocusFrameHMargin, nullptr, mTable) + 1);
    for (int position = 0; position < last; ++position)
    {
        const int column = header->logicalIndex(position);
        // A column with a delegate of its own shows icons, which do not grow.
        if (header->isSectionHidden(column) || mTable->itemDelegateForColumn(column) != nullptr)
        {
            continue;
        }
        const int width = header->sectionSize(column);
        Scaled &scaled = mColumns[column];
        if (scaled.width != width)
        {
            scaled = {.letters = std::max(width - margins, 0) / oldLetterWidth, .width = width};
        }
        const int wanted = qCeil(scaled.letters * newLetterWidth) + margins;
        // The user may have made the column narrower than its header.
        const int least = std::min(width, header->sectionSizeHint(column));
        header->resizeSection(column, std::max(wanted, least));
        scaled.width = header->sectionSize(column);
    }
}

void ColumnWidthScaler::Forget()
{
    mColumns.clear();
}
