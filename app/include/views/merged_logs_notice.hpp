/**
 * @brief The line over a table that holds several logs, with a way to give each its own tab.
 *
 * Files that are opened together become one table, which is not always what was meant. MergedLogsNotice says so and
 * offers the separate tabs. LogSession knows which logs they are and when the offer ends, TabNoticeArea shows the
 * line, and SessionOpener opens the tabs.
 */
#pragma once

#include <QWidget>

class QAction;
class QLabel;

namespace logapp
{

/** @brief A line with a text, a button and a way to close it. */
class MergedLogsNotice : public QWidget
{
    Q_OBJECT

public:
    /** @brief Creates the line. The button triggers the action that opens the separate tabs. */
    explicit MergedLogsNotice(QAction *separateTabs, QWidget *parent = nullptr);

    /** @brief Says how many logs the table holds. */
    void SetLogCount(int count);

signals:
    /** @brief The user does not want to see the line. */
    void closeRequested();

private:
    QLabel *mText;
};

} // namespace logapp
