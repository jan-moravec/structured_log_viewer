/**
 * @brief Sizes the column of field names in a table of names and values.
 *
 * Long names would leave the values no room. FieldNameColumn starts the column with the width of the longest name, but
 * gives it only a part of the table, shortens longer names and shows them whole in a tooltip. The user can drag the
 * border, and the dragged width is kept while the program runs, in every such table. The remembered state holds it.
 *
 * It belongs to the record details and knows nothing about logs.
 */
#pragma once

#include <QObject>

class QEvent;
class QTableWidget;

namespace logapp
{

class RememberedState;

/** @brief Keeps the first column of a table of two columns at a useful width. */
class FieldNameColumn : public QObject
{
    Q_OBJECT

public:
    /** @brief The largest part of the table that the names get unless the user drags the border, in percent. */
    static constexpr int LARGEST_PERCENT = 40;

    /**
     * @brief Takes over the sizing of the first column.
     *
     * The table needs its two columns already, and it becomes the parent of this object.
     */
    FieldNameColumn(RememberedState &remembered, QTableWidget *table);

    /** @brief Works out the width again. Call it after the names or their fonts changed. */
    void Update();

    /** @brief Follows the size of the table. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /** @brief The column of the values has another width now. */
    void widthChanged();

private:
    /** @brief Takes over a width that the user dragged to. */
    void OnSectionResized(int column, int width);
    /** @brief Gives each name that does not fit a tooltip with all of it. */
    void UpdateTooltips() const;

    RememberedState &mRemembered;
    QTableWidget *mTable;
    /** @brief Whether this object resizes the column now, and not the user. */
    bool mResizing = false;
};

} // namespace logapp
