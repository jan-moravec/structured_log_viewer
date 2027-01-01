/**
 * @brief The table of a tab together with everything that says something about it.
 *
 * A tab can have strips above its table, a notice over the rows and a start page in place of the table. Which of them
 * show follows from the state of the session, and TabNoticeArea holds that one rule. LogSessionView puts it next to
 * the overview rail and the progress strip.
 */
#pragma once

#include "views/tab_commands.hpp"

#include <QPointer>
#include <QWidget>

class QLabel;
class QVBoxLayout;

namespace logapp
{

class LogSession;
class LogTableView;
class MergedLogsNotice;
class NoRowsNotice;
class OpenFailureStrip;

/** @brief Holds the table of one tab and shows the notices that fit it. */
class TabNoticeArea : public QWidget
{
    Q_OBJECT

public:
    /** @brief Takes the table into its layout. The table already has its model, and the session outlives the area. */
    TabNoticeArea(LogSession &session, LogTableView &table, QWidget *parent = nullptr);

    /** @brief Gives the buttons of the notices their actions. Call it before the session has anything to say. */
    void SetCommands(const TabCommands &commands)
    {
        mCommands = commands;
    }

    /**
     * @brief Takes a page that covers the rows of the table while nothing is open.
     *
     * The area owns the page from now on and shows it whenever the table says so, see LogTableView::ShowsStartPage.
     * The page has to pass the focus on to one of its widgets. The headers stay visible, because a loaded
     * configuration can have columns before it has a log.
     */
    void SetStartPage(QWidget *page);

    /** @brief Whether the start page covers the table. */
    [[nodiscard]] bool ShowsStartPage() const;

    /** @brief Enables or disables the table. A focus that the table loses this way comes back with it. */
    void SetTableEnabled(bool enabled);

    /** @brief Keeps the start page over the rows of the table. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /** @brief The start page appeared or disappeared. */
    void startPageShownChanged();

private:
    /** @brief Decides which of the notices show. */
    void Update();

    /** @brief Shows the logs that the session could not open. */
    void ShowFailures();

    /** @brief Shows or hides the strip about a network stream that can be started. */
    void ShowListenStrip(bool wanted);

    /** @brief Shows how many logs the table holds, or nothing for zero. */
    void ShowMergedLogs(int count);

    /** @brief Says how many rows the filter hides if it hides all of them, or nothing for zero. */
    void ShowHiddenRows(int rows);

    /** @brief Shows or hides the start page. The focus moves between the page and the table, so it is never covered. */
    void ShowStartPage(bool wanted);

    /** @brief Moves the start page over the rows of the table. */
    void PlaceStartPage();

    void CreateListenStrip();

    LogSession &mSession;
    LogTableView &mTable;
    TabCommands mCommands;
    QVBoxLayout *mLayout = nullptr;

    // Each notice is null until it has something to say for the first time.
    OpenFailureStrip *mFailureStrip = nullptr;
    QWidget *mListenStrip = nullptr;
    QLabel *mListenLabel = nullptr;
    MergedLogsNotice *mMergedLogsNotice = nullptr;
    NoRowsNotice *mNoRowsNotice = nullptr;

    QWidget *mStartPage = nullptr;

    // What has the focus in the place of the table or the start page while an operation disables the table.
    QPointer<QWidget> mFocusDuringOperation;
};

} // namespace logapp
