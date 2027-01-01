/**
 * @brief The search field with its options, its arrows and the number of matches.
 *
 * FindRecordWidget only collects what the user searches for and shows the result. FindController does the search, and
 * FindBar puts the widget into a window. The two talk through signals, because the matches belong to the session of
 * the selected tab.
 */
#pragma once

#include "models/find_query.hpp"

#include <QString>
#include <QWidget>

#include <cstdint>

class QAction;
class QEvent;
class QKeyEvent;
class QLabel;
class QLineEdit;
class QObject;
class QTimer;
class QToolButton;

namespace logapp
{

/**
 * @brief The contents of the find bar.
 *
 * Return goes to the next match, Shift+Return to the previous one, and Escape closes the bar. The matches are counted a
 * moment after the last change, so typing a word needs one count.
 */
class FindRecordWidget : public QWidget
{
    Q_OBJECT
public:
    explicit FindRecordWidget(QWidget *parent = nullptr);

public slots:
    /** @brief Puts the cursor into the search field and selects its text, so that typing replaces it. */
    void SetEditFocus();

    /**
     * @brief Shows how many matches there are, or that there are none.
     * @param current Position of the current row among the matches, starting with 1, or 0 if it is none of them.
     * @param total Number of matches.
     * @param overflowed Whether there can be more matches than the total.
     */
    void SetMatchInfo(int current, int total, bool overflowed = false);

    /** @brief Shows that the pattern cannot be used, with the reason in the tooltip. */
    void ShowInvalidPattern(const QString &reason);

    /** @brief Shows no result, for a bar without a search. */
    void ClearResult();

    /** @brief Counts the matches again in a moment, if there is a search. */
    void BumpMatchCountDebounce();

    /** @brief What the user searches for now. */
    [[nodiscard]] FindQuery Query() const;

    /**
     * @brief Shows another query, without searching for it.
     *
     * The result of the last query goes away, and the matches of this one are counted a moment later.
     */
    void RestoreQuery(const FindQuery &query);

    /**
     * @brief Returns whether the user changed the text or an option since the last call.
     *
     * Only then may the search move the selection. The matches are also counted for new rows and for another tab.
     */
    [[nodiscard]] bool TakeEdit() noexcept;

    /** @brief Forgets that the matches should be counted, and any change that was not taken. */
    void CancelPendingMatchCountRequest();

signals:
    /** @brief The user pressed Escape. */
    void dismissed();

    /** @brief The user wants to go to the next or to the previous match. */
    void FindRecords(const FindQuery &query, bool next);

    /** @brief The query or the rows changed, so the matches have to be counted. The text is empty without a search. */
    void MatchCountRequested(const FindQuery &query);

public:
    /** @brief Handles Return in the search field before the field does. */
    bool eventFilter(QObject *watched, QEvent *event) override;

protected:
    /** @brief Handles Return on the buttons. */
    void keyPressEvent(QKeyEvent *event) override;

    /** @brief Follows a change of the theme or of the font. */
    void changeEvent(QEvent *event) override;

    /** @brief Paints the arrows again for a screen with another scale. */
    bool event(QEvent *event) override;

private slots:
    void FindNext();
    void FindPrevious();

    /** @brief Counts the matches a moment after the query changed. */
    void RequestMatchCountSoon();

    void EmitMatchCountRequest();

private:
    /** @brief What the bar says about the last search. */
    enum class Result : std::uint8_t
    {
        None,
        Matches,
        NoMatch,
        InvalidPattern,
    };

    /** @brief Shows a result. The arrows can be used only if there are matches. */
    void ShowResult(Result result, const QString &text, const QString &explanation = {});

    /** @brief Paints a result that needs attention in the error color of the theme. */
    void RefreshResultColor();

    /** @brief Reserves room for the longest usual result, so that the arrows stay where they are. */
    void RefreshResultWidth();

    void RefreshArrowIcons();

    /** @brief Adds a button for an option of the search, and counts the matches again when the user changes it. */
    QToolButton *AddOption(const QString &name, const QString &symbol, const QString &toolTip);

    QLineEdit *mEdit = nullptr;
    QAction *mCaseAction = nullptr;
    QAction *mRegexAction = nullptr;
    QAction *mWildcardsAction = nullptr;
    QToolButton *mButtonNext = nullptr;
    QToolButton *mButtonPrevious = nullptr;
    QLabel *mMatchCountLabel = nullptr;
    Result mResult = Result::None;

    /** @brief Runs out a moment after the last change. */
    QTimer *mMatchCountTimer = nullptr;

    /** @brief Limits the wait while changes keep coming, such as from a live stream. */
    QTimer *mMatchCountMaxAgeTimer = nullptr;

    /** @brief Set during the signal, because both timers can run out at the same time. */
    bool mEmittingMatchCountRequest = false;

    /** @brief The user changed the search, and TakeEdit was not called yet. */
    bool mEdited = false;

    /** @brief Set while RestoreQuery changes the fields, which is not an edit by the user. */
    bool mRestoring = false;
};

} // namespace logapp
