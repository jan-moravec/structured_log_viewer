/**
 * @brief The panel that lists the parse and open errors of the selected tab.
 *
 * The errors belong to the ParseErrorModel of the session. The dock only shows that model, so it keeps nothing of its
 * own for a tab. WindowDocks creates the dock and binds it to the selected tab.
 */
#pragma once

#include "support/scoped_connections.hpp"

#include <QDockWidget>
#include <QPointer>
#include <QString>

class QCloseEvent;
class QLabel;
class QListView;
class QModelIndex;
class QPoint;
class QPushButton;

namespace logapp
{

class ParseErrorModel;
class LogSession;
struct SessionBindContext;

class ParseErrorsDock : public QDockWidget
{
    Q_OBJECT

public:
    explicit ParseErrorsDock(QWidget *parent = nullptr);

    /** @brief Shows the errors of a session. An unbound context empties the dock. */
    void Bind(const SessionBindContext &context);

signals:
    /** @brief Emitted when the session that is shown gets its first errors. */
    void firstBatchArrived();

    /**
     * @brief Emitted when the user activates an error that has a line, by double-click or Enter.
     * @param source Path of the source the lines belong to. Empty when the error is not tied to one source.
     * @param firstLine First line of the error, counted from 1.
     * @param lastLine Last line of the error, counted from 1.
     */
    void errorActivated(const QString &source, quint64 firstLine, quint64 lastLine);

    /** @brief Emitted when the user closes the dock. */
    void closed();

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void ShowMenu(const QPoint &position);

    /** @brief Asks to show the line that an error is about. Does nothing if it is about no line. */
    void GoToLineOf(const QModelIndex &error);

    /** @brief Shows the numbers of errors in the summary and in the title. */
    void RefreshSummary();

    /** @brief Copies the selected errors with their headings to the clipboard. */
    void CopySelection() const;

    QListView *mList = nullptr;
    QLabel *mSummary = nullptr;
    QPushButton *mClearButton = nullptr;

    QPointer<LogSession> mSession;
    QPointer<ParseErrorModel> mModel;
    ScopedConnections mConnections;

    /** @brief Whether the list goes to its end after the errors that are being added. */
    bool mFollowsAppend = false;
};

} // namespace logapp
