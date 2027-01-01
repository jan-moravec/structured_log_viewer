#include "docks/parse_errors_dock.hpp"

#include "docks/session_bind_context.hpp"
#include "models/parse_error_model.hpp"
#include "session/log_session.hpp"
#include "support/keyboard_menu.hpp"

#include <QAbstractItemView>
#include <QAction>
#include <QClipboard>
#include <QCloseEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QListView>
#include <QMenu>
#include <QPoint>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QVBoxLayout>
#include <QWidget>

namespace logapp
{

namespace
{
constexpr int OUTER_MARGIN = 6;
constexpr int HEADER_SPACING = 6;
constexpr int LAYOUT_SPACING = 4;

/** A list that is scrolled to within this distance of its end counts as being at the end. */
constexpr int AUTO_FOLLOW_TAIL_SLACK_PX = 4;
} // namespace

ParseErrorsDock::ParseErrorsDock(QWidget *parent)
    : QDockWidget(tr("Parse Errors"), parent)
{
    setObjectName(QStringLiteral("parseErrorsDock"));
    setAllowedAreas(Qt::AllDockWidgetAreas);
    setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);

    auto *body = new QWidget(this);
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(OUTER_MARGIN, OUTER_MARGIN, OUTER_MARGIN, OUTER_MARGIN);
    layout->setSpacing(LAYOUT_SPACING);

    auto *header = new QHBoxLayout();
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(HEADER_SPACING);

    mSummary = new QLabel(body);
    mSummary->setObjectName(QStringLiteral("parseErrorsSummary"));
    mSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    header->addWidget(mSummary, /*stretch=*/1);

    mClearButton = new QPushButton(tr("Clear"), body);
    mClearButton->setObjectName(QStringLiteral("parseErrorsClear"));
    mClearButton->setFlat(true);
    mClearButton->setCursor(Qt::PointingHandCursor);
    header->addWidget(mClearButton);

    layout->addLayout(header);

    mList = new QListView(body);
    mList->setObjectName(QStringLiteral("parseErrorsList"));
    // Read-only diagnostic data; selectable so Ctrl+C can copy entries.
    mList->setSelectionMode(QAbstractItemView::ExtendedSelection);
    mList->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mList->setUniformItemSizes(false);
    // A message is read as a whole, so it takes as many lines as it needs at the width of the panel.
    mList->setWordWrap(true);
    mList->setTextElideMode(Qt::ElideNone);
    mList->setResizeMode(QListView::Adjust);
    mList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    mList->setAlternatingRowColors(true);
    layout->addWidget(mList, /*stretch=*/1);
    body->setFocusProxy(mList);

    setWidget(body);

    connect(mClearButton, &QPushButton::clicked, this, [this] {
        if (mModel != nullptr)
        {
            mModel->Clear();
        }
    });
    connect(mList, &QListView::activated, this, &ParseErrorsDock::GoToLineOf);
    mList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(mList, &QWidget::customContextMenuRequested, this, &ParseErrorsDock::ShowMenu);
    OpenMenuWithKeys(mList);

    // Ctrl+C on `body` (not `mList`) so the shortcut still fires
    // after the user clicks Clear (which moves focus off the list).
    auto *copyShortcut = new QShortcut(QKeySequence::Copy, body);
    copyShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(copyShortcut, &QShortcut::activated, this, &ParseErrorsDock::CopySelection);

    RefreshSummary();
}

void ParseErrorsDock::Bind(const SessionBindContext &context)
{
    LogSession *const session = context.session.data();
    ParseErrorModel *const model = session != nullptr ? session->ParseErrors() : nullptr;
    // An empty binding is never the same as before: a session that was deleted left its numbers behind.
    if (model != nullptr && model == mModel)
    {
        return;
    }

    mConnections.Clear();
    mSession = session;
    mModel = model;
    mFollowsAppend = false;

    // The view makes a new selection model for each model, and leaves the old one to its owner.
    const QItemSelectionModel *const selection = mList->selectionModel();
    mList->setModel(model);
    delete selection;

    if (model != nullptr)
    {
        mConnections += connect(model, &ParseErrorModel::countsChanged, this, &ParseErrorsDock::RefreshSummary);
        mConnections += connect(model, &ParseErrorModel::firstBatchArrived, this, &ParseErrorsDock::firstBatchArrived);
        // The errors of a file are read from the first one. A live tail follows the newest one, but only while the
        // user is already at the end of the list.
        mConnections += connect(model, &ParseErrorModel::aboutToAppend, this, [this] {
            const QScrollBar *const bar = mList->verticalScrollBar();
            mFollowsAppend = mSession != nullptr && mSession->Source().IsLive() &&
                             (bar->maximum() - bar->value()) <= AUTO_FOLLOW_TAIL_SLACK_PX;
        });
        mConnections += connect(model, &ParseErrorModel::appended, this, [this] {
            if (mFollowsAppend)
            {
                mList->scrollToBottom();
            }
        });
    }
    RefreshSummary();
}

void ParseErrorsDock::GoToLineOf(const QModelIndex &error)
{
    if (const quint64 firstLine = error.data(ParseErrorModel::FirstLineRole).toULongLong(); firstLine != 0)
    {
        emit errorActivated(
            error.data(ParseErrorModel::SourceRole).toString(),
            firstLine,
            error.data(ParseErrorModel::LastLineRole).toULongLong()
        );
    }
}

void ParseErrorsDock::ShowMenu(const QPoint &position)
{
    const QModelIndex error = mList->indexAt(position);
    // The titles between the errors cannot be selected.
    if (!error.flags().testFlag(Qt::ItemIsSelectable))
    {
        return;
    }
    auto *const menu = new QMenu(mList);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(tr("Copy"), this, &ParseErrorsDock::CopySelection);
    // The list can change while the menu is open, but the selected error is the one that was clicked.
    QAction *const goToLine = menu->addAction(tr("Go to Line"), this, [this] { GoToLineOf(mList->currentIndex()); });
    goToLine->setEnabled(error.data(ParseErrorModel::FirstLineRole).toULongLong() != 0);
    menu->popup(mList->viewport()->mapToGlobal(position));
}

void ParseErrorsDock::closeEvent(QCloseEvent *event)
{
    QDockWidget::closeEvent(event);
    if (event->isAccepted())
    {
        emit closed();
    }
}

void ParseErrorsDock::CopySelection() const
{
    if (mModel == nullptr)
    {
        return;
    }
    if (const QString text = mModel->TextOf(mList->selectionModel()->selectedIndexes()); !text.isEmpty())
    {
        QGuiApplication::clipboard()->setText(text);
    }
}

void ParseErrorsDock::RefreshSummary()
{
    const int count = mModel != nullptr ? mModel->ErrorCount() : 0;
    const int dropped = mModel != nullptr ? mModel->DroppedCount() : 0;
    if (count == 0)
    {
        mSummary->setText(tr("No parse errors."));
    }
    else if (dropped > 0)
    {
        mSummary->setText(tr("%Ln errors; %L1 earlier dropped.", nullptr, count).arg(dropped));
    }
    else
    {
        mSummary->setText(tr("%Ln errors.", nullptr, count));
    }
    mClearButton->setEnabled(count > 0 || dropped > 0);
    // The title is also the text of the tab when the panel shares its place.
    const int total = count + dropped;
    setWindowTitle(total == 0 ? tr("Parse Errors") : tr("Parse Errors (%L1)").arg(total));
}

} // namespace logapp
