/**
 * @brief The fields for a range of time, with a limit that can be left out on either side.
 *
 * ConditionForm contains one for its time conditions. The fields show the local time of the log in milliseconds, which
 * cannot express every time, so the widget remembers the exact times behind them and returns them for a side that
 * nobody changed.
 */
#pragma once

#include <loglib/config/filter_expression.hpp>

#include <QList>
#include <QWidget>

#include <cstdint>
#include <optional>
#include <utility>

class QCheckBox;
class QDate;
class QDateEdit;
class QDateTime;
class QLabel;
class QTime;
class QTimeEdit;

namespace logapp
{

class LogModel;

/** @brief A date, a time and a box for no limit, for each end of a range. */
class TimeRangeFields : public QWidget
{
    Q_OBJECT

public:
    /** @brief Creates the fields. The model gives the time zone and must outlive the widget. */
    explicit TimeRangeFields(const LogModel &model, QWidget *parent = nullptr);

    /**
     * @brief Shows a range. Sends no edited.
     *
     * @param seed Times for the fields of a side without a limit, so that the user starts near the data if they add
     * one.
     */
    void SetRange(const loglib::TimeCondition &range, std::optional<std::pair<std::int64_t, std::int64_t>> seed);

    /** @brief The range that the fields say. */
    [[nodiscard]] loglib::TimeCondition Range() const;

    /** @brief The labels in front of the fields, to line them up with those around. */
    [[nodiscard]] QList<QLabel *> Labels() const
    {
        return mLabels;
    }

signals:
    /** @brief The user changed a side of the range. */
    void edited();

private:
    /** @brief Disables the date and time of a side without a limit and keeps the end at or after the begin. */
    void OnFieldChanged();

    /** @brief Removes the limits that SyncTimeLimits puts on the date and time edits. */
    void ClearTimeLimits();

    /**
     * @brief Limits the date and time edits so that the end is not before the begin.
     *
     * There is no limit while either side is unbounded.
     */
    void SyncTimeLimits();

    /** @brief The time that the fields of one side say, or the loaded time while they still show it. */
    [[nodiscard]] std::int64_t TimeFromEdits(const QDate &date, const QTime &time, std::int64_t loaded) const;

    /** @brief The local time of the log for a time, held in a UTC QDateTime, so Qt applies no zone of its own. */
    [[nodiscard]] QDateTime ToWallClock(std::int64_t timestamp) const;

    const LogModel &mModel;

    QDateEdit *mBeginDate;
    QTimeEdit *mBeginTime;
    QCheckBox *mBeginUnbounded;
    QDateEdit *mEndDate;
    QTimeEdit *mEndTime;
    QCheckBox *mEndUnbounded;
    QList<QLabel *> mLabels;

    // The exact times that SetRange put into the fields.
    std::int64_t mLoadedBegin = 0;
    std::int64_t mLoadedEnd = 0;

    // Set while the fields are filled, because they report that as changes too.
    bool mLoading = false;
};

} // namespace logapp
