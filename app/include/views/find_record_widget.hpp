#pragma once

#include "models/find_query.hpp"

#include <QWidget>

class QAction;
class QEvent;
class QIcon;
class QKeyEvent;
class QLabel;
class QLineEdit;
class QObject;
class QTimer;
class QToolButton;

/**
 * @brief Incremental find bar with regex and wildcard modes.
 *
 * Return and Shift+Return navigate matches, while Escape dismisses
 * the host dock. Match-count requests are debounced and answered
 * through `SetMatchInfo()`.
 */
class FindRecordWidget : public QWidget
{
    Q_OBJECT
public:
    explicit FindRecordWidget(QWidget *parent = nullptr);

public slots:
    /** @brief Focuses the search field and selects its contents. */
    void SetEditFocus();

    /**
     * @brief Updates the match-count indicator.
     * @param current One-based current match, or a non-positive value when unknown.
     * @param total Total matches, or a non-positive value to clear the label.
     * @param overflowed Whether `total` is a lower bound.
     */
    void SetMatchInfo(int current, int total, bool overflowed = false);

    /** @brief Closes the nearest host dock, if present. */
    void DismissBar();

    /** @brief Arms match recounting for a non-empty query. */
    void BumpMatchCountDebounce();

    /** @brief What the user searches for now. */
    [[nodiscard]] FindQuery Query() const;

    /** @brief Shows another query, without searching for it. Its matches are counted a moment later. */
    void RestoreQuery(const FindQuery &query);

    /** @brief Stops both pending match-count timers. */
    void CancelPendingMatchCountRequest();

signals:
    /** @brief The user wants to go to the next or to the previous match. */
    void FindRecords(const FindQuery &query, bool next);

    /** @brief The query or the rows changed, so the matches have to be counted. The text is empty without a search. */
    void MatchCountRequested(const FindQuery &query);

public:
    /**
     * @brief Handles Return navigation in the search field.
     * @param watched Object receiving the event.
     * @param event Event being filtered.
     * @return True when a navigation key is consumed.
     */
    bool eventFilter(QObject *watched, QEvent *event) override;

protected:
    void keyPressEvent(QKeyEvent *event) override;

    /**
     * @brief Repaints arrow icons after palette or style changes.
     * @param event Change event.
     */
    void changeEvent(QEvent *event) override;

    /**
     * @brief Refreshes arrow icons after device-pixel-ratio changes.
     * @param event Event to dispatch.
     * @return The result of `QWidget::event()`.
     */
    bool event(QEvent *event) override;

private slots:
    void FindNext();
    void FindPrevious();

    /** @brief Schedules a match-count request after query changes. */
    void RequestMatchCountSoon();

    /** @brief Emits one match-count request and stops both timers. */
    void EmitMatchCountRequest();

private:
    QLineEdit *mEdit = nullptr;
    QAction *mWildcardsAction = nullptr;
    QAction *mRegexAction = nullptr;
    QToolButton *mButtonNext = nullptr;
    QToolButton *mButtonPrevious = nullptr;
    QLabel *mMatchCountLabel = nullptr;

    // Trailing-edge debounce coalesces rapid changes into one scan.
    QTimer *mMatchCountTimer = nullptr;

    // Max-age timer guarantees an update during continuous activity.
    QTimer *mMatchCountMaxAgeTimer = nullptr;

    // Prevents both timers from emitting the same request.
    bool mEmittingMatchCountRequest = false;

    /** @brief Rebuilds navigation icons for the current palette and DPI. */
    void RefreshArrowIcons();
};
