/**
 * @brief The page that an empty tab shows in the place of the table.
 *
 * It offers the ways to open a log, the last sessions and a few shortcuts. The buttons and shortcuts belong to the
 * actions of the window, so their names, keys and states are the same as in the menus. LogSessionView puts the page
 * over its table while nothing is open, and MainWindow creates one for each tab.
 */
#pragma once

#include <QList>
#include <QPointer>
#include <QString>
#include <QWidget>

class QAction;
class QBoxLayout;
class QLabel;
class QMenu;
class QPushButton;
class RecentSessionButton;
class SessionHistoryManager;

/** @brief The start page of one tab. */
class StartPage : public QWidget
{
    Q_OBJECT

public:
    /** @brief What the window offers on the page. The page owns none of it. */
    struct Content
    {
        /** @brief The ways to open a log. Each gets a button. */
        QList<QAction *> open;

        /** @brief The actions whose shortcuts are listed. */
        QList<QAction *> shortcuts;

        /** @brief The menu with all recent sessions. */
        QMenu *recentSessions = nullptr;

        /** @brief Lists the recent sessions. Not owned. */
        // NOLINTNEXTLINE(cppcoreguidelines-avoid-const-or-ref-data-members)
        SessionHistoryManager &history;
    };

    explicit StartPage(const Content &content, QWidget *parent = nullptr);

signals:
    /** @brief The user wants to open a recent session, given by its id in the history. */
    void sessionChosen(const QString &uuid);

protected:
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    /** @brief Looks for the recent sessions again, because files may have come or gone. */
    void showEvent(QShowEvent *event) override;

private:
    [[nodiscard]] QPushButton *CreateOpenButton(QAction *action);
    [[nodiscard]] QWidget *CreateRecentSessions(QMenu *all);
    [[nodiscard]] QWidget *CreateShortcuts(const QList<QAction *> &actions);

    /** @brief Derives the larger fonts from the font of the page. */
    void UpdateFonts();

    void ListRecentSessions();

    /**
     * @brief Shows as much as fits.
     *
     * The shortcuts go first when the space is small, then the recent sessions from the oldest on, and then the texts
     * at the top. The buttons stay.
     */
    void Arrange();

    QPointer<SessionHistoryManager> mHistory;

    QLabel *mTitle;
    QLabel *mHint;
    QWidget *mButtons;
    QBoxLayout *mButtonLayout;
    QWidget *mRecent;
    QLabel *mRecentTitle = nullptr;
    QList<RecentSessionButton *> mSessions;
    QPushButton *mAllSessions = nullptr;
    QWidget *mShortcuts;

    /** @brief How many of the session buttons have a session. */
    qsizetype mSessionCount = 0;
};
