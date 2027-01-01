#include "views/tab_notice_area.hpp"

#include "models/log_filter_model.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_description.hpp"
#include "session/session_loader.hpp"
#include "views/log_table_view.hpp"
#include "views/merged_logs_notice.hpp"
#include "views/no_rows_notice.hpp"
#include "views/open_failure_strip.hpp"

#include <QAbstractItemModel>
#include <QAction>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPoint>
#include <QPushButton>
#include <QRect>
#include <QString>
#include <QVBoxLayout>

namespace logapp
{

namespace
{

constexpr int STRIP_MARGIN_H = 4;
constexpr int STRIP_MARGIN_V = 2;
constexpr int STRIP_SPACING = 6;

} // namespace

TabNoticeArea::TabNoticeArea(LogSession &session, LogTableView &table, QWidget *parent)
    : QWidget(parent), mSession(session), mTable(table), mLayout(new QVBoxLayout(this))
{
    mLayout->setContentsMargins(0, 0, 0, 0);
    mLayout->setSpacing(0);
    mLayout->addWidget(&mTable, 1);
    setFocusProxy(&mTable);

    mTable.SetStartPageCondition([&session] { return session.IsBlank() && !session.CanStartListening(); });

    // Opening a log without valid rows changes no rows, but it changes the presentation.
    connect(&session, &LogSession::presentationChanged, this, &TabNoticeArea::Update);
    connect(session.Loader(), &SessionLoader::openFailuresChanged, this, &TabNoticeArea::Update);
    connect(session.Loader(), &SessionLoader::mergedLogsChanged, this, &TabNoticeArea::Update);
    // The proxy was connected to the model first, so both counts are up to date here.
    for (const QAbstractItemModel *const rows : {
             static_cast<const QAbstractItemModel *>(session.FilterProxy()),
             static_cast<const QAbstractItemModel *>(session.Model()),
         })
    {
        connect(rows, &QAbstractItemModel::rowsInserted, this, &TabNoticeArea::Update);
        connect(rows, &QAbstractItemModel::rowsRemoved, this, &TabNoticeArea::Update);
        connect(rows, &QAbstractItemModel::modelReset, this, &TabNoticeArea::Update);
        connect(rows, &QAbstractItemModel::layoutChanged, this, &TabNoticeArea::Update);
    }
}

void TabNoticeArea::Update()
{
    const SessionLoader &loader = *mSession.Loader();
    ShowFailures();
    // The strip about a failed attempt takes its place until the user closes it or opens something.
    ShowListenStrip(loader.OpenFailures().empty() && mSession.CanStartListening());
    ShowMergedLogs(static_cast<int>(loader.MergedLogs().size()));
    ShowHiddenRows(mSession.FilterProxy()->rowCount() == 0 ? mSession.Model()->rowCount() : 0);
    ShowStartPage(mStartPage != nullptr && mTable.ShowsStartPage());
}

void TabNoticeArea::ShowFailures()
{
    const SessionLoader *const loader = mSession.Loader();
    if (mFailureStrip == nullptr)
    {
        if (loader->OpenFailures().empty())
        {
            return;
        }
        mFailureStrip = new OpenFailureStrip(
            {
                .open = mCommands.open,
                .regexTemplates = mCommands.regexTemplates,
                .changeAddress = mCommands.changeFailedAddress,
            },
            this
        );
        connect(mFailureStrip, &OpenFailureStrip::closeRequested, loader, &SessionLoader::ClearOpenFailures);
        mLayout->insertWidget(0, mFailureStrip);
    }
    mFailureStrip->Show(loader->OpenFailures());
}

void TabNoticeArea::ShowListenStrip(bool wanted)
{
    if (!wanted)
    {
        if (mListenStrip != nullptr)
        {
            mListenStrip->hide();
        }
        return;
    }
    if (mListenStrip == nullptr)
    {
        CreateListenStrip();
    }
    const QString address = LabelsOf(mSession).sourceLabel;
    const QString &error = mSession.Loader()->ListenError();
    mListenLabel->setText(
        error.isEmpty() ? tr("This tab is not listening on %1.").arg(address)
                        : tr("Could not listen on %1: %2").arg(address, error)
    );
    mListenStrip->show();
}

void TabNoticeArea::CreateListenStrip()
{
    mListenStrip = new QWidget(this);
    mListenStrip->setObjectName(QStringLiteral("listenStrip"));
    mListenLabel = new QLabel(mListenStrip);
    mListenLabel->setObjectName(QStringLiteral("listenLabel"));
    // The text can come from a file.
    mListenLabel->setTextFormat(Qt::PlainText);
    mListenLabel->setWordWrap(true);

    auto *const layout = new QHBoxLayout(mListenStrip);
    layout->setContentsMargins(STRIP_MARGIN_H, STRIP_MARGIN_V, STRIP_MARGIN_H, STRIP_MARGIN_V);
    layout->setSpacing(STRIP_SPACING);
    layout->addWidget(mListenLabel, 1);

    const auto addButton = [this, layout](const QString &text, const QString &objectName, QAction *command) {
        auto *const button = new QPushButton(text, mListenStrip);
        button->setObjectName(objectName);
        if (command != nullptr)
        {
            connect(button, &QPushButton::clicked, command, &QAction::trigger);
        }
        layout->addWidget(button);
    };
    addButton(tr("Start Listening"), QStringLiteral("startListeningButton"), mCommands.startListening);
    addButton(tr("Change Address\u2026"), QStringLiteral("changeAddressButton"), mCommands.changeAddress);

    mLayout->insertWidget(0, mListenStrip);
}

void TabNoticeArea::ShowMergedLogs(int count)
{
    if (mMergedLogsNotice == nullptr)
    {
        if (count == 0)
        {
            return;
        }
        mMergedLogsNotice = new MergedLogsNotice(mCommands.separateTabs, this);
        connect(
            mMergedLogsNotice, &MergedLogsNotice::closeRequested, mSession.Loader(), &SessionLoader::DismissMergedLogs
        );
        // Directly over the table, so that a line about a failure is above it.
        mLayout->insertWidget(mLayout->indexOf(&mTable), mMergedLogsNotice);
    }
    mMergedLogsNotice->SetLogCount(count);
    mMergedLogsNotice->setVisible(count > 0);
}

void TabNoticeArea::ShowHiddenRows(int rows)
{
    if (rows == 0)
    {
        if (mNoRowsNotice != nullptr)
        {
            mNoRowsNotice->hide();
        }
        return;
    }
    if (mNoRowsNotice == nullptr)
    {
        mNoRowsNotice = new NoRowsNotice(&mTable, mCommands.clearFilters, mCommands.advancedFilter);
    }
    mNoRowsNotice->SetHiddenRows(rows);
    mNoRowsNotice->raise();
    mNoRowsNotice->show();
}

void TabNoticeArea::SetStartPage(QWidget *page)
{
    mStartPage = page;
    page->hide();
    page->setParent(this);
    mTable.installEventFilter(this);
    mTable.viewport()->installEventFilter(this);
    Update();
}

bool TabNoticeArea::ShowsStartPage() const
{
    return mStartPage != nullptr && !mStartPage->isHidden();
}

void TabNoticeArea::PlaceStartPage()
{
    const QWidget *const rows = mTable.viewport();
    mStartPage->setGeometry(QRect(rows->mapTo(this, QPoint(0, 0)), rows->size()));
}

void TabNoticeArea::ShowStartPage(bool wanted)
{
    if (wanted == ShowsStartPage())
    {
        return;
    }
    // In a tab that is not selected, this is what gets the focus when it is.
    const QWidget *const focused = isVisible() ? window()->focusWidget() : focusWidget();
    if (wanted)
    {
        PlaceStartPage();
        mStartPage->raise();
        mStartPage->show();
        emit startPageShownChanged();
        setFocusProxy(mStartPage->focusProxy());
        if (focused == &mTable)
        {
            mStartPage->setFocus(Qt::OtherFocusReason);
        }
        return;
    }
    setFocusProxy(&mTable);
    const bool hadFocus = mStartPage->isAncestorOf(focused);
    if (hadFocus)
    {
        mTable.setFocus(Qt::OtherFocusReason);
    }
    mStartPage->hide();
    emit startPageShownChanged();
    if (hadFocus && !mTable.isEnabled())
    {
        mFocusDuringOperation = window()->focusWidget();
    }
}

void TabNoticeArea::SetTableEnabled(bool enabled)
{
    const bool hadFocus = isVisible() && mTable.isEnabled() && window()->focusWidget() == &mTable;
    mTable.setEnabled(enabled);
    if (!enabled && hadFocus)
    {
        // Qt has moved the focus to some other widget.
        mFocusDuringOperation = window()->focusWidget();
    }
    if (enabled && mFocusDuringOperation != nullptr)
    {
        // Take the focus back, unless the user has moved it.
        if (isVisible() && window()->focusWidget() == mFocusDuringOperation)
        {
            setFocus(Qt::OtherFocusReason);
        }
        mFocusDuringOperation = nullptr;
    }
}

bool TabNoticeArea::eventFilter(QObject *watched, QEvent *event)
{
    if (mStartPage != nullptr && (event->type() == QEvent::Resize || event->type() == QEvent::Move))
    {
        PlaceStartPage();
    }
    return QWidget::eventFilter(watched, event);
}

} // namespace logapp
