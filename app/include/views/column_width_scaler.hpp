/**
 * @brief Keeps the columns of a table in proportion when the font of its cells changes.
 *
 * Fitting the columns again would undo the widths that the user chose. So ColumnWidthScaler makes every column wider or
 * narrower by as much as the letters. LogTableView has one and tells it about each change of the font.
 */
#pragma once

#include <QHash>
#include <QtTypes>

class QTableView;

namespace logapp
{

/** @brief Scales the columns of one table. */
class ColumnWidthScaler
{
public:
    /** @brief Creates the scaler of a table, which is not owned and must outlive it. */
    explicit ColumnWidthScaler(QTableView *table);

    /**
     * @brief Makes the columns fit letters of another width.
     *
     * A column never gets too narrow for its header, because the font of the header does not change. The table must
     * still have the widths for the old letters. The last column fills the rest of the table and keeps doing so. The
     * level column stays as it is while it shows icons. A hidden column is scaled too, so it fits when it is shown
     * again.
     */
    void Scale(qreal oldLetterWidth, qreal newLetterWidth);

    /** @brief Forgets the columns. Call it when columns were added, removed or moved. */
    void Forget();

private:
    /** @brief What a column was scaled to. */
    struct Scaled
    {
        /** @brief How many letters fit into the column. It is exact, so scaling back gives the old width again. */
        qreal letters = 0;

        /** @brief The width it got. If the column has another one now, somebody else changed it. */
        int width = 0;
    };

    /** @brief Scales one column, which must not be hidden. The margins are the space beside its text. */
    void ScaleColumn(int column, int margins, qreal oldLetterWidth, qreal newLetterWidth);

    QTableView *mTable;
    QHash<int, Scaled> mColumns;
};

} // namespace logapp
