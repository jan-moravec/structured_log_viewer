/**
 * @brief The line over a table that holds several logs, with a way to give each its own tab.
 *
 * Files that are opened together become one table, which is not always what was meant. MergedLogsNotice says so and
 * offers the separate tabs. LogSession knows which logs they are and when the offer ends, LogSessionView shows the
 * line, and SessionOpener opens the tabs.
 */
#pragma once

#include <QWidget>

class QLabel;

/** @brief A line with a text, a button and a way to close it. */
class MergedLogsNotice : public QWidget
{
    Q_OBJECT

public:
    explicit MergedLogsNotice(QWidget *parent = nullptr);

    /** @brief Says how many logs the table holds. */
    void SetLogCount(int count);

signals:
    /** @brief The user wants a tab for each log. */
    void splitRequested();

    /** @brief The user does not want to see the line. */
    void closeRequested();

private:
    QLabel *mText;
};
