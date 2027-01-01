#include "views/merged_logs_notice.hpp"

#include "views/tab_commands.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QStyle>
#include <QToolButton>

namespace logapp
{

namespace
{

constexpr int MARGIN_H = 4;
constexpr int MARGIN_V = 2;
constexpr int SPACING = 6;

} // namespace

MergedLogsNotice::MergedLogsNotice(QAction *separateTabs, QWidget *parent)
    : QWidget(parent), mText(new QLabel(this))
{
    setObjectName(QStringLiteral("mergedLogsNotice"));
    mText->setObjectName(QStringLiteral("mergedLogsLabel"));
    mText->setWordWrap(true);

    auto *const split = new QPushButton(tr("Open in Separate Tabs"), this);
    split->setObjectName(QStringLiteral("mergedLogsSplitButton"));
    TriggerOnClick(split, separateTabs);

    auto *const close = new QToolButton(this);
    close->setObjectName(QStringLiteral("mergedLogsCloseButton"));
    close->setIcon(style()->standardIcon(QStyle::SP_TitleBarCloseButton, nullptr, this));
    close->setAutoRaise(true);
    close->setToolTip(tr("Close"));
    close->setAccessibleName(tr("Close"));
    connect(close, &QToolButton::clicked, this, &MergedLogsNotice::closeRequested);

    auto *const layout = new QHBoxLayout(this);
    layout->setContentsMargins(MARGIN_H, MARGIN_V, MARGIN_H, MARGIN_V);
    layout->setSpacing(SPACING);
    layout->addWidget(mText, 1);
    layout->addWidget(split);
    layout->addWidget(close);
}

void MergedLogsNotice::SetLogCount(int count)
{
    mText->setText(tr("%n logs are shown together in this table.", nullptr, count));
}

} // namespace logapp
