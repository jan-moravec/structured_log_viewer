/**
 * @brief Shows the state of the selected tab in the status bar of its window.
 *
 * StatusPanel puts labels and buttons at the right end of the status bar. They say what is being read, how many rows
 * are shown, whether the rows are filtered or sorted, and whether something is wrong with the columns or the lines.
 * After anchors were removed, they also offer to undo that. The panel follows the session of the selected tab on its
 * own. MainWindow only binds it and carries out the clicks.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <QObject>
#include <QPointer>
#include <QTimer>

#include <chrono>

class QLabel;
class QPushButton;
class QStatusBar;

namespace logapp
{

class LogSession;

/** @brief The permanent part of the status bar of one window. */
class StatusPanel : public QObject
{
    Q_OBJECT

public:
    /** @brief How long a message about something that just happened stays in the status bar. */
    static constexpr std::chrono::milliseconds MESSAGE_TIMEOUT{5000};

    /** @brief How long the panel mentions that a followed file was rotated. */
    static constexpr std::chrono::milliseconds ROTATION_NOTICE_TIME{3000};

    /** @brief Adds the labels and buttons to the bar, which also becomes the parent. They are hidden until Bind. */
    explicit StatusPanel(QStatusBar *bar);

    /** @brief Shows a session and follows it until the next call. */
    void Bind(LogSession *session);

    /** @brief Shows what the session reads. Call it from time to time during a live tail, because it shows the time. */
    void RefreshSource();

    /** @brief Shows how many columns have values of another type than the configured one. */
    void RefreshMismatchedColumns();

signals:
    void clearFiltersClicked();
    void clearSortClicked();
    void mismatchedColumnsClicked();
    void parseErrorsClicked();
    void undoRemovalClicked();

private:
    /** @brief Shows how many parse errors are listed, and how many older ones were dropped from the list. */
    void ShowParseErrorCount(int count, int droppedCount);

    void RefreshRows();
    void RefreshFilterProblem();
    void RefreshSort();

    /** @brief Offers to undo the last removal of anchors, for as long as the session does. */
    void RefreshRemovedAnchors();

    QLabel *mRemovedAnchorsLabel = nullptr;
    QPushButton *mUndoRemovalButton = nullptr;
    QLabel *mSourceLabel = nullptr;
    QLabel *mRowsLabel = nullptr;
    QLabel *mFilterProblemLabel = nullptr;
    QPushButton *mClearFiltersButton = nullptr;
    QPushButton *mClearSortButton = nullptr;
    QPushButton *mMismatchedColumnsButton = nullptr;
    QPushButton *mParseErrorsButton = nullptr;

    QPointer<LogSession> mSession;
    ScopedConnections mConnections;

    /** @brief Runs while the panel mentions a rotation of the shown session. */
    QTimer mRotationNotice;
};

} // namespace logapp
