#include "views/no_rows_notice.hpp"

#include "views/tab_commands.hpp"

#include <QAbstractScrollArea>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

namespace logapp
{

NoRowsNotice::NoRowsNotice(QAbstractScrollArea *table, QAction *clearFilters, QAction *advancedFilter)
    : QFrame(table), mTable(table), mCount(new QLabel(this))
{
    setObjectName(QStringLiteral("noRowsNotice"));
    // It lies on the rows, so it has their colors.
    setBackgroundRole(QPalette::Base);
    setForegroundRole(QPalette::Text);
    setAutoFillBackground(true);

    auto *const title = new QLabel(tr("No rows match the filter."), this);
    title->setObjectName(QStringLiteral("noRowsNoticeTitle"));
    mCount->setObjectName(QStringLiteral("noRowsNoticeCount"));
    for (QLabel *const label : {title, mCount})
    {
        label->setForegroundRole(QPalette::Text);
        label->setAlignment(Qt::AlignCenter);
    }

    auto *const clear = new QPushButton(tr("Clear All Filters"), this);
    clear->setObjectName(QStringLiteral("noRowsClearFiltersButton"));
    TriggerOnClick(clear, clearFilters);
    auto *const advanced = new QPushButton(tr("Advanced Filter\u2026"), this);
    advanced->setObjectName(QStringLiteral("noRowsAdvancedFilterButton"));
    TriggerOnClick(advanced, advancedFilter);

    auto *const buttons = new QHBoxLayout();
    buttons->addStretch(1);
    for (QPushButton *const button : {clear, advanced})
    {
        // Tab reaches the buttons, but a click leaves the focus where it was.
        button->setFocusPolicy(Qt::TabFocus);
        button->setAutoDefault(false);
        buttons->addWidget(button);
    }
    buttons->addStretch(1);

    auto *const layout = new QVBoxLayout(this);
    layout->addWidget(title);
    layout->addWidget(mCount);
    layout->addLayout(buttons);

    table->viewport()->installEventFilter(this);
    hide();
}

void NoRowsNotice::SetHiddenRows(int rows)
{
    mCount->setText(tr("%Ln rows are hidden.", nullptr, rows));
    Place();
}

bool NoRowsNotice::eventFilter(QObject *watched, QEvent *event)
{
    // The type comes first. The rows still send events while the table is destroyed and can no longer be asked for
    // them.
    if ((event->type() == QEvent::Resize || event->type() == QEvent::Move) && watched == mTable->viewport())
    {
        Place();
    }
    return QFrame::eventFilter(watched, event);
}

bool NoRowsNotice::event(QEvent *event)
{
    const bool handled = QFrame::event(event);
    if (event->type() == QEvent::LayoutRequest)
    {
        Place();
    }
    return handled;
}

void NoRowsNotice::Place()
{
    const QRect rows = mTable->viewport()->geometry();
    const QSize size = sizeHint().boundedTo(rows.size());
    setGeometry(QRect(rows.center() - QPoint(size.width() / 2, size.height() / 2), size));
}

} // namespace logapp
