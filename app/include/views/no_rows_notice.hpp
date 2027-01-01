/**
 * @brief Says over the empty table that the filter hides every row, and offers the ways back.
 *
 * Without it a filter that matches nothing leaves a blank table, which looks like an empty log. TabNoticeArea creates
 * one for its table and decides when it is shown. The buttons of the notice trigger actions of the window.
 */
#pragma once

#include <QFrame>

class QAbstractScrollArea;
class QAction;
class QLabel;

namespace logapp
{

/** @brief A small box in the middle of the rows of a table. The header stays free. */
class NoRowsNotice : public QFrame
{
    Q_OBJECT

public:
    /**
     * @brief Creates a hidden notice that stays in the middle of the rows of the table, which owns it.
     *
     * The two actions are those of the buttons.
     */
    NoRowsNotice(QAbstractScrollArea *table, QAction *clearFilters, QAction *advancedFilter);

    /** @brief Says how many rows the filter hides. */
    void SetHiddenRows(int rows);

    /** @brief Follows the size of the rows of the table. */
    bool eventFilter(QObject *watched, QEvent *event) override;

protected:
    /** @brief Takes its new size after a change of a text or of the font. */
    bool event(QEvent *event) override;

private:
    /** @brief Moves the notice to the middle of the rows. */
    void Place();

    QAbstractScrollArea *mTable;
    QLabel *mCount;
};

} // namespace logapp
