#include "views/progress_strip.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QString>

#include <algorithm>

namespace logapp
{

namespace
{

constexpr int PERCENT_MAX = 100;
constexpr int MARGIN_H = 4;
constexpr int MARGIN_V = 2;
constexpr int SPACING = 6;

} // namespace

ProgressStrip::ProgressStrip(QWidget *parent)
    : QWidget(parent),
      mLabel(new QLabel(this)),
      mBar(new QProgressBar(this)),
      mCancel(new QPushButton(tr("Cancel"), this))
{
    setObjectName(QStringLiteral("sessionProgressStrip"));
    mLabel->setObjectName(QStringLiteral("sessionProgressLabel"));
    mBar->setObjectName(QStringLiteral("sessionProgressBar"));
    mBar->setRange(0, PERCENT_MAX);
    mBar->setValue(0);
    mBar->setTextVisible(true);
    mCancel->setObjectName(QStringLiteral("sessionProgressCancelButton"));
    connect(mCancel, &QPushButton::clicked, this, &ProgressStrip::cancelRequested);

    auto *const layout = new QHBoxLayout(this);
    layout->setContentsMargins(MARGIN_H, MARGIN_V, MARGIN_H, MARGIN_V);
    layout->setSpacing(SPACING);
    layout->addWidget(mLabel, 0);
    layout->addWidget(mBar, 1);
    layout->addWidget(mCancel, 0);
    hide();
}

void ProgressStrip::ShowProgress(const QString &label, int percent)
{
    mLabel->setText(label);
    if (percent < 0)
    {
        // A range of zero to zero makes the style show that the bar is busy.
        mBar->setRange(0, 0);
    }
    else
    {
        mBar->setRange(0, PERCENT_MAX);
        mBar->setValue(std::min(percent, PERCENT_MAX));
    }
    show();
}

void ProgressStrip::HideProgress()
{
    if (isHidden())
    {
        return;
    }
    hide();
    mBar->setRange(0, PERCENT_MAX);
    mBar->setValue(0);
    mLabel->clear();
}

} // namespace logapp
