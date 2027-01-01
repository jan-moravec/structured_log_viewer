/**
 * @brief The widths, order and visibility of the columns in the table of a tab.
 *
 * The model says which columns there are, in which order and which of them are shown. ColumnView keeps the header of
 * the table in line with it, moves a column of the model when the user drags its header, fits the columns to new rows
 * and keeps the widths that the user chose. Every tab has one.
 */
#pragma once

#include <QObject>
#include <QString>

#include <map>
#include <string>
#include <vector>

namespace logapp
{

class LogSession;
class LogTableView;

/** @brief Looks after the header of one table. */
class ColumnView : public QObject
{
    Q_OBJECT

public:
    /** @brief The table must have its model already. The session and the table must outlive this object. */
    ColumnView(LogSession &session, LogTableView &table, QObject *parent);

    /** @brief Shows or hides a column. Hiding the column that the rows are sorted by also ends the sorting. */
    void SetVisible(int column, bool visible);

    /**
     * @brief Shows and hides the columns as the model says.
     *
     * The model does not report a change of the visibility, so call this after changing it there.
     */
    void ApplyVisibility();

    /**
     * @brief Makes the visible columns as wide as their content. The last one fills the rest of the table.
     *
     * A table that was never shown has no size, so this then waits until it is.
     */
    void Fit();

    /** @brief Reads the kept widths from the header again. Call it after the font of the cells changed them. */
    void ReadChosenWidthsAgain();

    /** @brief Fits the columns when the table is shown for the first time, if that had to wait. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /** @brief A message for the status bar. */
    void statusMessageRequested(const QString &message);

private:
    /** @brief Moves a column of the model after the user dragged its header. */
    void OnHeaderSectionMoved(int column, int oldPosition, int newPosition);

    /** @brief Keeps the width that the user gave a column. */
    void RememberWidth(int column);

    /** @brief Puts the sections of the header back in the order of the model. */
    void ResetHeaderOrder();

    // NOLINTBEGIN(cppcoreguidelines-avoid-const-or-ref-data-members)
    LogSession &mSession;
    LogTableView &mTable;
    // NOLINTEND(cppcoreguidelines-avoid-const-or-ref-data-members)

    // Set while a column moves, because putting the header in order reports moves too.
    bool mMovingColumn = false;

    // The widths that the user chose, by the keys of the column, because positions change.
    std::map<std::vector<std::string>, int> mChosenWidths;

    bool mWasShown = false;
    bool mFitPending = false;
};

} // namespace logapp
