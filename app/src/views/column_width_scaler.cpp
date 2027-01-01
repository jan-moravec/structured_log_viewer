#include "views/column_width_scaler.hpp"

#include <QHeaderView>
#include <QSignalBlocker>
#include <QStyle>
#include <QTableView>
#include <QtMath>

#include <algorithm>

namespace logapp
{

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
    for (int position = 0; position < header->count(); ++position)
    {
        const int column = header->logicalIndex(position);
        // A column with a delegate of its own shows icons, which do not grow.
        if (position == last || mTable->itemDelegateForColumn(column) != nullptr)
        {
            continue;
        }
        if (!header->isSectionHidden(column))
        {
            ScaleColumn(column, margins, oldLetterWidth, newLetterWidth);
            continue;
        }
        // The header tells the width of a column only while it is shown. Nobody else has to know about this moment.
        const QSignalBlocker blocker(header);
        const bool stretch = header->stretchLastSection();
        header->setStretchLastSection(false);
        header->showSection(column);
        ScaleColumn(column, margins, oldLetterWidth, newLetterWidth);
        header->hideSection(column);
        header->setStretchLastSection(stretch);
    }
}

void ColumnWidthScaler::ScaleColumn(int column, int margins, qreal oldLetterWidth, qreal newLetterWidth)
{
    QHeaderView *const header = mTable->horizontalHeader();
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

void ColumnWidthScaler::Forget()
{
    mColumns.clear();
}

} // namespace logapp
