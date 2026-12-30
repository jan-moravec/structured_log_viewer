#include "docks/parse_errors_dock.hpp"

#include "docks/session_bind_context.hpp"
#include "session/log_session.hpp"
#include "support/keyboard_menu.hpp"

#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QCloseEvent>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QLocale>
#include <QMenu>
#include <QPoint>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QStringList>
#include <QStyle>
#include <QVBoxLayout>
#include <QWidget>

#include <utility>

namespace
{
constexpr int OUTER_MARGIN = 6;
constexpr int HEADER_SPACING = 6;
constexpr int LAYOUT_SPACING = 4;

/// Flag on the trailing overflow footer item so we can identify it.
constexpr int OVERFLOW_FOOTER_ROLE = Qt::UserRole + 1;

/// Slack on the scrollbar's `max - value`; inside this band we treat
/// the user as "still at the tail" and auto-follow new batches.
constexpr int AUTO_FOLLOW_TAIL_SLACK_PX = 4;

/// The first and last line an error refers to, for a later jump to the line. Both are 0 when the error has no line.
constexpr int FIRST_LINE_ROLE = Qt::UserRole + 2;
constexpr int LAST_LINE_ROLE = Qt::UserRole + 3;

/** The path of the source the error's lines belong to. Empty when the error is not tied to one source. */
constexpr int SOURCE_ROLE = Qt::UserRole + 4;

QListWidgetItem *MakeErrorItem(const QIcon &icon, const loglib::ParseError &error, const QString &source)
{
    const QString text = QString::fromStdString(loglib::FormatParseError(error));
    auto *item = new QListWidgetItem(icon, text);
    item->setToolTip(text);
    item->setData(FIRST_LINE_ROLE, static_cast<qulonglong>(error.firstLine));
    item->setData(LAST_LINE_ROLE, static_cast<qulonglong>(error.lastLine));
    item->setData(SOURCE_ROLE, source);
    return item;
}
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
    mClearButton->setEnabled(false);
    header->addWidget(mClearButton);

    layout->addLayout(header);

    mList = new QListWidget(body);
    mList->setObjectName(QStringLiteral("parseErrorsList"));
    // Read-only diagnostic data; selectable so Ctrl+C can copy entries.
    mList->setSelectionMode(QAbstractItemView::ExtendedSelection);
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

    connect(mClearButton, &QPushButton::clicked, this, &ParseErrorsDock::ClearErrors);
    connect(mList, &QListWidget::itemActivated, this, &ParseErrorsDock::GoToLineOf);
    mList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(mList, &QWidget::customContextMenuRequested, this, &ParseErrorsDock::ShowMenu);
    logapp::OpenMenuWithKeys(mList);

    // Ctrl+C on `body` (not `mList`) so the shortcut still fires
    // after the user clicks Clear (which moves focus off the list).
    auto *copyShortcut = new QShortcut(QKeySequence::Copy, body);
    copyShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(copyShortcut, &QShortcut::activated, this, &ParseErrorsDock::CopySelection);

    RefreshSummary();
}

void ParseErrorsDock::GoToLineOf(const QListWidgetItem *item)
{
    if (const quint64 firstLine = item->data(FIRST_LINE_ROLE).toULongLong(); firstLine != 0)
    {
        emit errorActivated(item->data(SOURCE_ROLE).toString(), firstLine, item->data(LAST_LINE_ROLE).toULongLong());
    }
}

void ParseErrorsDock::ShowMenu(const QPoint &position)
{
    const QListWidgetItem *const item = mList->itemAt(position);
    // The titles between the errors cannot be selected.
    if (item == nullptr || !item->flags().testFlag(Qt::ItemIsSelectable))
    {
        return;
    }
    auto *const menu = new QMenu(mList);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(tr("Copy"), this, &ParseErrorsDock::CopySelection);
    // The list can change while the menu is open, but the selected error is the one that was clicked.
    QAction *const goToLine = menu->addAction(tr("Go to Line"), this, [this] {
        if (const QListWidgetItem *const current = mList->currentItem(); current != nullptr)
        {
            GoToLineOf(current);
        }
    });
    goToLine->setEnabled(item->data(FIRST_LINE_ROLE).toULongLong() != 0);
    menu->popup(mList->viewport()->mapToGlobal(position));
}

void ParseErrorsDock::AppendErrors(const QString &title, const std::vector<std::string> &errors)
{
    AppendParseErrorsForSession(nullptr, title, MessagesAsParseErrors(errors));
}

void ParseErrorsDock::AppendParseErrors(const QString &title, const std::vector<loglib::ParseError> &errors)
{
    AppendParseErrorsForSession(nullptr, title, errors);
}

void ParseErrorsDock::AppendErrorsForSession(
    LogSession *originating, const QString &title, const std::vector<std::string> &errors
)
{
    AppendParseErrorsForSession(originating, title, MessagesAsParseErrors(errors));
}

void ParseErrorsDock::AppendParseErrorsForSession(
    LogSession *originating, const QString &title, const std::vector<loglib::ParseError> &errors, const QString &source
)
{
    if (errors.empty())
    {
        return;
    }

    // Guard against an empty title rendering as a blank bold row that
    // looks like a missing translation. All in-tree callers pass
    // `tr(...)`; the warning surfaces a future caller that forgets.
    QString effectiveTitle = title;
    if (effectiveTitle.isEmpty())
    {
        qWarning() << "ParseErrorsDock::AppendErrors: empty title; using fallback label";
        effectiveTitle = tr("Errors");
    }

    // A background session receives the batch in its own log only;
    // visible state always belongs to the currently bound session.
    const LogSession *bound = mBoundSession.data();
    if (originating != nullptr && originating != bound)
    {
        originating->AppendParseErrors(effectiveTitle, source, errors);
        return;
    }

    const QIcon warningIcon = QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning);

    const bool firstBatchOfSession = !mLog.hasSeenFirstBatch;

    // The errors of a file are read from the first one. A live tail follows the newest one, but only while the user is
    // already at the end of the list.
    const QScrollBar *vBar = mList->verticalScrollBar();
    const bool follow = bound != nullptr && bound->IsLiveTailSession() &&
                        (vBar->maximum() - vBar->value()) <= AUTO_FOLLOW_TAIL_SLACK_PX;

    // Strip the existing overflow footer so the new entries land
    // before it; we'll rebuild it at the tail below.
    if (const int last = mList->count() - 1; last >= 0)
    {
        const QListWidgetItem *tail = mList->item(last);
        if (tail != nullptr && tail->data(OVERFLOW_FOOTER_ROLE).toBool())
        {
            delete mList->takeItem(last);
        }
    }

    // Pre-trim a pathologically large batch so we don't mint items
    // we'd immediately delete -- and so the batch's own header isn't
    // evicted along with the surplus rows below it.
    size_t errorsBegin = 0;
    if (errors.size() > static_cast<size_t>(MAX_DISPLAYED_ERRORS))
    {
        errorsBegin = errors.size() - static_cast<size_t>(MAX_DISPLAYED_ERRORS);
    }

    // The log counts the errors that fall off, for the list below as well.
    mLog.Append({.title = effectiveTitle, .source = source, .errors = errors});

    // Group header (disabled so arrow keys step over it).
    auto *headerItem = new QListWidgetItem(effectiveTitle);
    QFont headerFont = headerItem->font();
    headerFont.setBold(true);
    headerItem->setFont(headerFont);
    headerItem->setFlags(Qt::ItemIsEnabled);
    mList->addItem(headerItem);

    for (size_t i = errorsBegin; i < errors.size(); ++i)
    {
        auto *item = MakeErrorItem(warningIcon, errors[i], source);
        item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
        mList->addItem(item);
        ++mErrorCount;
    }

    TrimToCap();
    // Rebuild the footer here (not inside `TrimToCap`) because a batch
    // sized exactly at the cap pre-trims (counted by the log)
    // without ever pushing `TrimToCap` past its no-op guard.
    RebuildOverflowFooter();

    if (follow)
    {
        mList->scrollToBottom();
    }
    RefreshSummary();
    if (firstBatchOfSession)
    {
        // Latch before emitting to guard against a re-entrant
        // `AppendErrors` from a connected slot.
        mLog.hasSeenFirstBatch = true;
        emit firstBatchArrived();
    }
}

void ParseErrorsDock::ClearErrors()
{
    if (mList->count() == 0 && mErrorCount == 0 && mLog.droppedCount == 0)
    {
        return;
    }
    mList->clear();
    mErrorCount = 0;
    // The first batch stays marked as seen, so the next error does not raise the dock the user just emptied.
    mLog.batches.clear();
    mLog.droppedCount = 0;
    // The bound session forgets them too, otherwise they would return with the tab.
    if (mBoundSession != nullptr)
    {
        mBoundSession->ClearParseErrors();
    }
    RefreshSummary();
}

void ParseErrorsDock::ResetSessionState()
{
    LogSession *const session = mBoundSession.data();
    const bool sessionLogIsEmpty =
        session == nullptr || (session->ParseErrorLog().batches.empty() && session->ParseErrorLog().droppedCount == 0 &&
                               !session->ParseErrorLog().hasSeenFirstBatch);
    // Every new session starts here, so an empty dock must not report changed counts each time.
    if (mList->count() == 0 && mErrorCount == 0 && mLog.droppedCount == 0 && !mLog.hasSeenFirstBatch &&
        sessionLogIsEmpty)
    {
        return;
    }
    mList->clear();
    mLog = {};
    mErrorCount = 0;
    // The stored errors go too, otherwise they would return with the tab.
    if (session != nullptr)
    {
        session->ResetParseErrorLog();
    }
    RefreshSummary();
}

void ParseErrorsDock::Bind(const SessionBindContext &context)
{
    LogSession *outgoing = mBoundSession.data();
    LogSession *incoming = context.session.data();

    // A live same-session bind is a no-op. Null equality must still
    // clear visible state after QPointer auto-null teardown.
    const bool sameSession = outgoing != nullptr && outgoing == incoming;
    if (sameSession)
    {
        return;
    }

    // Save-outgoing: capture the current visible state into the
    // outgoing session's log (only when outgoing is still alive;
    // a destroyed session's storage is gone).
    if (outgoing != nullptr)
    {
        outgoing->SetParseErrorLog(std::move(mLog));
    }

    // Clear the visible state before installing the new session's
    // pointer so any re-entrant slot triggered by `countChanged`
    // observes the unbound state.
    mList->clear();
    mLog = {};
    mErrorCount = 0;

    mBoundSession = incoming;

    // Load-incoming: replay the incoming session's log so the
    // visible list matches what the user last saw for this tab.
    // For an unbound context (incoming == null) the clear above
    // is the terminal state.
    if (incoming != nullptr)
    {
        ReplayLogIntoVisibleList(incoming->ParseErrorLog());
    }

    RefreshSummary();
}

void ParseErrorsDock::Unbind()
{
    // Equivalent to Bind(MakeUnbound()) with fewer branches for
    // teardown call sites that already know they want the empty
    // state.
    if (LogSession *session = mBoundSession.data(); session != nullptr)
    {
        session->SetParseErrorLog(std::move(mLog));
    }
    mBoundSession = nullptr;
    mLog = {};
    mList->clear();
    mErrorCount = 0;
    RefreshSummary();
}

LogSession *ParseErrorsDock::BoundSession() const noexcept
{
    return mBoundSession.data();
}

void ParseErrorsDock::ReplayLogIntoVisibleList(const SessionParseErrorLog &log)
{
    // The log was limited when its errors arrived, so the list needs no trimming.
    mLog = log;
    for (const auto &batch : log.batches)
    {
        const QIcon warningIcon = QApplication::style()->standardIcon(QStyle::SP_MessageBoxWarning);
        auto *headerItem = new QListWidgetItem(batch.title);
        QFont headerFont = headerItem->font();
        headerFont.setBold(true);
        headerItem->setFont(headerFont);
        headerItem->setFlags(Qt::ItemIsEnabled);
        mList->addItem(headerItem);
        for (const auto &error : batch.errors)
        {
            auto *item = MakeErrorItem(warningIcon, error, batch.source);
            item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
            mList->addItem(item);
            ++mErrorCount;
        }
    }
    // Restore the overflow footer if the incoming log carried a
    // dropped count.
    RebuildOverflowFooter();
}

void ParseErrorsDock::closeEvent(QCloseEvent *event)
{
    QDockWidget::closeEvent(event);
    if (event->isAccepted())
    {
        emit closed();
    }
}

void ParseErrorsDock::TrimToCap()
{
    if (mErrorCount <= MAX_DISPLAYED_ERRORS)
    {
        return;
    }
    // Walk from the top and evict until back under the cap. Group
    // headers don't count toward `mErrorCount` and ride along. We
    // stash the most recently evicted header so a partially-evicted
    // batch's survivors don't end up stranded below the next batch's
    // title.
    QString lastEvictedHeaderText;
    QFont lastEvictedHeaderFont;
    bool haveEvictedHeader = false;
    while (mList->count() > 0 && mErrorCount > MAX_DISPLAYED_ERRORS)
    {
        const QListWidgetItem *item = mList->takeItem(0);
        if (item == nullptr)
        {
            continue;
        }
        if (item->flags().testFlag(Qt::ItemIsSelectable))
        {
            --mErrorCount;
        }
        else if (!item->data(OVERFLOW_FOOTER_ROLE).toBool())
        {
            // Group header. Stash for possible re-insertion below.
            lastEvictedHeaderText = item->text();
            lastEvictedHeaderFont = item->font();
            haveEvictedHeader = true;
        }
        delete item;
    }

    // Re-mint the evicted header if its first surviving row is now
    // stranded at the top with no preceding header (otherwise the
    // user would see a wall of errors that look like they belong to
    // the next batch's header below them).
    if (haveEvictedHeader && mList->count() > 0)
    {
        const QListWidgetItem *first = mList->item(0);
        if (first != nullptr && first->flags().testFlag(Qt::ItemIsSelectable))
        {
            auto *replacement = new QListWidgetItem(lastEvictedHeaderText);
            replacement->setFont(lastEvictedHeaderFont);
            replacement->setFlags(Qt::ItemIsEnabled);
            mList->insertItem(0, replacement);
        }
    }

    // Compact orphan headers at the front: a header followed by
    // another header (or by nothing) lost its entire batch.
    while (mList->count() > 0)
    {
        const QListWidgetItem *first = mList->item(0);
        if (first == nullptr || first->flags().testFlag(Qt::ItemIsSelectable))
        {
            break;
        }
        // First item is a header. Look at its successor.
        const QListWidgetItem *second = mList->count() > 1 ? mList->item(1) : nullptr;
        const bool isOrphan = second == nullptr || !second->flags().testFlag(Qt::ItemIsSelectable);
        if (!isOrphan)
        {
            break;
        }
        delete mList->takeItem(0);
    }
}

void ParseErrorsDock::RebuildOverflowFooter()
{
    if (mLog.droppedCount <= 0)
    {
        return;
    }
    // Caller must strip any prior footer first; assert catches a
    // future refactor that would otherwise stack duplicates.
    Q_ASSERT(mList->count() == 0 || !mList->item(mList->count() - 1)->data(OVERFLOW_FOOTER_ROLE).toBool());
    auto *footer = new QListWidgetItem(tr("(\u2026 %Ln earlier errors dropped)", nullptr, mLog.droppedCount));
    QFont footerFont = footer->font();
    footerFont.setItalic(true);
    footer->setFont(footerFont);
    footer->setFlags(Qt::ItemIsEnabled);
    footer->setData(OVERFLOW_FOOTER_ROLE, true);
    mList->addItem(footer);
}

void ParseErrorsDock::CopySelection() const
{
    if (mList == nullptr)
    {
        return;
    }
    if (mList->selectedItems().isEmpty())
    {
        return;
    }

    // Walk the list once and synthesise the header above the first
    // selected row in each group, plus the overflow footer at the
    // bottom, so the pasted block reads as self-contained text.
    // Headers / footer are non-selectable, so the user never selects
    // them directly.
    QStringList lines;
    const int count = mList->count();
    const QListWidgetItem *currentHeader = nullptr;
    bool currentHeaderEmitted = false;
    bool sawAnyError = false;
    for (int i = 0; i < count; ++i)
    {
        const QListWidgetItem *item = mList->item(i);
        if (item == nullptr)
        {
            continue;
        }
        const bool isSelectable = item->flags().testFlag(Qt::ItemIsSelectable);
        if (!isSelectable)
        {
            // Either a group header (reset per-group tracking) or
            // the overflow footer (handled after the loop).
            if (!item->data(OVERFLOW_FOOTER_ROLE).toBool())
            {
                currentHeader = item;
                currentHeaderEmitted = false;
            }
            continue;
        }
        if (!item->isSelected())
        {
            continue;
        }
        if (currentHeader != nullptr && !currentHeaderEmitted)
        {
            lines.append(currentHeader->text());
            currentHeaderEmitted = true;
        }
        lines.append(item->text());
        sawAnyError = true;
    }
    if (sawAnyError)
    {
        // Append the overflow footer so the dropped count travels
        // with the copied excerpt.
        for (int i = count - 1; i >= 0; --i)
        {
            const QListWidgetItem *item = mList->item(i);
            if (item != nullptr && item->data(OVERFLOW_FOOTER_ROLE).toBool())
            {
                lines.append(item->text());
                break;
            }
        }
    }
    if (lines.isEmpty())
    {
        return;
    }
    QGuiApplication::clipboard()->setText(lines.join(QChar::fromLatin1('\n')));
}

void ParseErrorsDock::RefreshSummary()
{
    if (mErrorCount == 0)
    {
        mSummary->setText(tr("No parse errors."));
    }
    else if (mLog.droppedCount > 0)
    {
        mSummary->setText(tr("%Ln errors; %L1 earlier dropped.", nullptr, mErrorCount).arg(mLog.droppedCount));
    }
    else
    {
        mSummary->setText(tr("%Ln errors.", nullptr, mErrorCount));
    }
    mClearButton->setEnabled(mErrorCount > 0 || mLog.droppedCount > 0);
    // The title is also the text of the tab when the panel shares its place.
    const int total = mErrorCount + mLog.droppedCount;
    setWindowTitle(total == 0 ? tr("Parse Errors") : tr("Parse Errors (%L1)").arg(total));
    emit countChanged(mErrorCount, mLog.droppedCount);
}
