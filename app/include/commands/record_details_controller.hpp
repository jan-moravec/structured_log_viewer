/**
 * @brief Shows all fields of a row, in the record details dock or in a window of its own.
 *
 * RecordDetailsController keeps the dock on the row that is selected in the current tab. The dock shows only one row at
 * a time, so the user can also open a row in a separate window, which keeps what it shows even after the row is gone.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <QObject>
#include <QPointer>

class QModelIndex;
class QWidget;

namespace logapp
{

class FilterController;
class LogSession;
class LogSessionView;
class RecordDetailsDock;
class RememberedState;
class ThemeControl;

/** @brief Connects the record details dock to the selected row. */
class RecordDetailsController : public QObject
{
    Q_OBJECT

public:
    /**
     * @brief Creates the object for a dock. The windows it opens become children of window.
     *
     * The filters add the entries for the value of a field to the menu of the dock.
     */
    RecordDetailsController(
        RecordDetailsDock *dock,
        FilterController *filters,
        const ThemeControl &theme,
        RememberedState &remembered,
        QWidget *window
    );

    /** @brief Follows the selected row of a tab until the next call. */
    void Bind(LogSession *session, LogSessionView *view);

    /** @brief Shows a row of the table in the dock and brings the dock to the front. */
    void ShowRow(const QModelIndex &row);

    /** @brief Updates the dock to the selected row. A hidden dock is not updated. */
    void FollowSelection();

    /** @brief Opens a window with the fields of a row, given by its position in the model. */
    void OpenWindow(int sourceRow);

private:
    RecordDetailsDock *mDock;
    const ThemeControl *mTheme;
    RememberedState &mRemembered;
    QWidget *mWindow;

    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
    ScopedConnections mConnections;
};

} // namespace logapp
