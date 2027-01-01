#include "dialogs/time_range_fields.hpp"

#include "models/log_model.hpp"

#include <loglib/time/time_zone_context.hpp>

#include <QCheckBox>
#include <QDateEdit>
#include <QDateTime>
#include <QGridLayout>
#include <QLabel>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QTimeEdit>
#include <QTimeZone>

#include <algorithm>

namespace logapp
{

namespace
{

// Qt counts milliseconds, the library microseconds.
constexpr std::int64_t MICROSECONDS_PER_MILLISECOND = 1000;

} // namespace

TimeRangeFields::TimeRangeFields(const LogModel &model, QWidget *parent)
    : QWidget(parent),
      mModel(model),
      mBeginDate(new QDateEdit(this)),
      mBeginTime(new QTimeEdit(this)),
      mBeginUnbounded(new QCheckBox(tr("No sta&rt limit"), this)),
      mEndDate(new QDateEdit(this)),
      mEndTime(new QTimeEdit(this)),
      mEndUnbounded(new QCheckBox(tr("No end li&mit"), this))
{
    mBeginDate->setObjectName(QStringLiteral("beginDateEdit"));
    mBeginTime->setObjectName(QStringLiteral("beginTimeEdit"));
    mBeginTime->setAccessibleName(tr("From time"));
    mBeginUnbounded->setObjectName(QStringLiteral("beginUnboundedCheckBox"));
    mEndDate->setObjectName(QStringLiteral("endDateEdit"));
    mEndTime->setObjectName(QStringLiteral("endTimeEdit"));
    mEndTime->setAccessibleName(tr("To time"));
    mEndUnbounded->setObjectName(QStringLiteral("endUnboundedCheckBox"));
    mBeginTime->setDisplayFormat("HH:mm:ss.zzz");
    mEndTime->setDisplayFormat("HH:mm:ss.zzz");

    // The edits hold the local time of the log; UTC keeps Qt from shifting it through the zone of the computer.
    for (QDateTimeEdit *const edit : {
             static_cast<QDateTimeEdit *>(mBeginDate),
             static_cast<QDateTimeEdit *>(mBeginTime),
             static_cast<QDateTimeEdit *>(mEndDate),
             static_cast<QDateTimeEdit *>(mEndTime),
         })
    {
        edit->setTimeZone(QTimeZone::utc());
    }

    // A grid keeps the fields of both limits in line.
    auto *const grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    const auto addLimit = [this, grid](int row, const QString &text, QWidget *date, QWidget *time, QWidget *noLimit) {
        auto *const label = new QLabel(text, this);
        label->setBuddy(date);
        mLabels.append(label);
        grid->addWidget(label, row, 0);
        grid->addWidget(date, row, 1);
        grid->addWidget(time, row, 2);
        grid->addWidget(noLimit, row, 3);
    };
    addLimit(0, tr("&From:"), mBeginDate, mBeginTime, mBeginUnbounded);
    addLimit(1, tr("&To:"), mEndDate, mEndTime, mEndUnbounded);
    grid->setColumnStretch(3, 1);
    grid->setRowStretch(2, 1);

    for (const QDateEdit *const date : {mBeginDate, mEndDate})
    {
        connect(date, &QDateEdit::dateChanged, this, &TimeRangeFields::OnFieldChanged);
    }
    for (const QTimeEdit *const time : {mBeginTime, mEndTime})
    {
        connect(time, &QTimeEdit::timeChanged, this, &TimeRangeFields::OnFieldChanged);
    }
    for (const QCheckBox *const box : {mBeginUnbounded, mEndUnbounded})
    {
        connect(box, &QCheckBox::toggled, this, &TimeRangeFields::OnFieldChanged);
    }
}

void TimeRangeFields::SetRange(
    const loglib::TimeCondition &range, std::optional<std::pair<std::int64_t, std::int64_t>> seed
)
{
    mLoading = true;
    const auto guard = qScopeGuard([this] { mLoading = false; });

    // A side without a limit shows a time of the log, of the other side, or now, in this order.
    const auto seedFor =
        [](std::optional<std::int64_t> own, std::optional<std::int64_t> fromLog, std::optional<std::int64_t> other) {
            const std::int64_t now = QDateTime::currentMSecsSinceEpoch() * MICROSECONDS_PER_MILLISECOND;
            return own.value_or(fromLog.value_or(other.value_or(now)));
        };
    const auto fromLog = [&seed](bool end) {
        return seed.has_value() ? std::optional(end ? seed->second : seed->first) : std::nullopt;
    };
    // Kept exactly, because the fields cut microseconds. Without them, a limit at the last time of the log would leave
    // out the last row.
    mLoadedBegin = seedFor(range.begin, fromLog(false), range.end);
    mLoadedEnd = seedFor(range.end, fromLog(true), range.begin);
    const QDateTime begin = ToWallClock(mLoadedBegin);
    const QDateTime end = ToWallClock(mLoadedEnd);

    // Drop the old limits first, so that they cannot clamp the new values.
    ClearTimeLimits();
    mBeginDate->setDateTime(begin);
    mBeginTime->setDateTime(begin);
    mEndDate->setDateTime(end);
    mEndTime->setDateTime(end);
    mBeginUnbounded->setChecked(!range.begin.has_value());
    mEndUnbounded->setChecked(!range.end.has_value());
    for (QWidget *const field : {static_cast<QWidget *>(mBeginDate), static_cast<QWidget *>(mBeginTime)})
    {
        field->setEnabled(range.begin.has_value());
    }
    for (QWidget *const field : {static_cast<QWidget *>(mEndDate), static_cast<QWidget *>(mEndTime)})
    {
        field->setEnabled(range.end.has_value());
    }
    // Limits would move one end of a range that is the wrong way round, and the fields show what they were given.
    if (!range.begin.has_value() || !range.end.has_value() || *range.begin <= *range.end)
    {
        SyncTimeLimits();
    }
}

loglib::TimeCondition TimeRangeFields::Range() const
{
    loglib::TimeCondition range;
    if (!mBeginUnbounded->isChecked())
    {
        range.begin = TimeFromEdits(mBeginDate->date(), mBeginTime->time(), mLoadedBegin);
    }
    if (!mEndUnbounded->isChecked())
    {
        range.end = TimeFromEdits(mEndDate->date(), mEndTime->time(), mLoadedEnd);
    }
    // Both sides can show the same millisecond while only the begin has microseconds.
    if (range.begin.has_value() && range.end.has_value() && *range.end < *range.begin &&
        ToWallClock(*range.end) == ToWallClock(*range.begin))
    {
        range.end = range.begin;
    }
    return range;
}

void TimeRangeFields::OnFieldChanged()
{
    if (mLoading)
    {
        return;
    }
    mBeginDate->setEnabled(!mBeginUnbounded->isChecked());
    mBeginTime->setEnabled(!mBeginUnbounded->isChecked());
    mEndDate->setEnabled(!mEndUnbounded->isChecked());
    mEndTime->setEnabled(!mEndUnbounded->isChecked());
    SyncTimeLimits();
    emit edited();
}

void TimeRangeFields::ClearTimeLimits()
{
    mBeginDate->clearMaximumDate();
    mBeginTime->clearMaximumTime();
    mEndDate->clearMinimumDate();
    mEndTime->clearMinimumTime();
}

void TimeRangeFields::SyncTimeLimits()
{
    // Moving a limit can clamp an edit, which would report a change.
    const QSignalBlocker beginDateBlocker(mBeginDate);
    const QSignalBlocker beginTimeBlocker(mBeginTime);
    const QSignalBlocker endDateBlocker(mEndDate);
    const QSignalBlocker endTimeBlocker(mEndTime);
    ClearTimeLimits();
    // A side that is not used must not restrict the other one.
    if (mBeginUnbounded->isChecked() || mEndUnbounded->isChecked())
    {
        return;
    }
    mEndDate->setMinimumDate(mBeginDate->date());
    mBeginDate->setMaximumDate(mEndDate->date());
    // The time of day only matters within one day: 22:00 to 02:00 is a valid range when the end is on a later date.
    if (mBeginDate->date() == mEndDate->date())
    {
        mEndTime->setMinimumTime(mBeginTime->time());
        mBeginTime->setMaximumTime(mEndTime->time());
    }
}

std::int64_t TimeRangeFields::TimeFromEdits(const QDate &date, const QTime &time, std::int64_t loaded) const
{
    const QDateTime wallClock(date, time, QTimeZone::utc());
    // Cut microseconds, and an hour that occurs twice when the clocks go back, would move the limit otherwise.
    if (ToWallClock(loaded) == wallClock)
    {
        return loaded;
    }
    return mModel.TimeZone().LocalToUtc(wallClock.toMSecsSinceEpoch() * MICROSECONDS_PER_MILLISECOND);
}

QDateTime TimeRangeFields::ToWallClock(std::int64_t timestamp) const
{
    const std::int64_t local = mModel.TimeZone().UtcToLocal(timestamp);
    return QDateTime::fromMSecsSinceEpoch(local / MICROSECONDS_PER_MILLISECOND, QTimeZone::utc());
}

} // namespace logapp
