#include "window/session_tabs.hpp"

#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/session_loader.hpp"
#include "support/menu_text.hpp"
#include "support/time_zones.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <QAction>
#include <QCoreApplication>
#include <QEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLatin1Char>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QPoint>
#include <QStackedWidget>
#include <QStringList>
#include <QTabBar>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <utility>

namespace
{

/** How a tab shows what its session is doing. */
struct OperationMark
{
    SessionOperationState state;
    const char *symbol;
    const char *word;
};

/** The first one that applies is shown, so the ones that need attention come first. */
constexpr std::array OPERATION_MARKS = {
    OperationMark{
        .state = SessionOperationState::Failed,
        .symbol = "\u26A0",
        .word = QT_TRANSLATE_NOOP("SessionTabs", "Failed"),
    },
    OperationMark{
        .state = SessionOperationState::Disconnected,
        .symbol = "\u2205",
        .word = QT_TRANSLATE_NOOP("SessionTabs", "Disconnected"),
    },
    OperationMark{
        .state = SessionOperationState::Listening,
        .symbol = "\u25CB",
        .word = QT_TRANSLATE_NOOP("SessionTabs", "Listening"),
    },
    OperationMark{
        .state = SessionOperationState::Paused,
        .symbol = "\u23F8",
        .word = QT_TRANSLATE_NOOP("SessionTabs", "Paused"),
    },
    OperationMark{
        .state = SessionOperationState::Ingesting,
        .symbol = "\u25B6",
        .word = QT_TRANSLATE_NOOP("SessionTabs", "Ingesting"),
    },
    OperationMark{
        .state = SessionOperationState::Decompressing,
        .symbol = "\u21BB",
        .word = QT_TRANSLATE_NOOP("SessionTabs", "Decompressing"),
    },
    OperationMark{
        .state = SessionOperationState::Exporting,
        .symbol = "\u21E7",
        .word = QT_TRANSLATE_NOOP("SessionTabs", "Exporting"),
    },
    OperationMark{
        .state = SessionOperationState::Parsing,
        .symbol = "\u2026",
        .word = QT_TRANSLATE_NOOP("SessionTabs", "Parsing"),
    },
    OperationMark{
        .state = SessionOperationState::SourceWaiting,
        .symbol = "\u29D6",
        .word = QT_TRANSLATE_NOOP("SessionTabs", "Waiting"),
    },
};

QString NameOf(const SessionPresentationSnapshot &snapshot)
{
    return snapshot.shortLabel.isEmpty() ? SessionTabs::tr("Untitled") : snapshot.shortLabel;
}

QString TabTitle(const LogSession &session, const SessionPresentationSnapshot &snapshot)
{
    QString title = NameOf(snapshot);
    // The iterator of an array is a pointer only in some standard libraries.
    // NOLINTNEXTLINE(readability-qualified-auto)
    const auto mark = std::ranges::find_if(OPERATION_MARKS, [&snapshot](const OperationMark &candidate) {
        return (snapshot.operations & static_cast<std::uint32_t>(candidate.state)) != 0;
    });
    if (mark != OPERATION_MARKS.end())
    {
        title =
            QStringLiteral("%1 %2 \u2014 %3").arg(QString::fromUtf8(mark->symbol), title, SessionTabs::tr(mark->word));
    }
    if (session.HasUnsavedChanges())
    {
        title += QStringLiteral(" \u25CF");
    }
    if (snapshot.errorCount > 0)
    {
        title += QStringLiteral(" !");
    }
    return title;
}

QString TabToolTip(const LogSession &session, const SessionPresentationSnapshot &snapshot)
{
    QStringList lines;
    lines << (snapshot.tooltip.isEmpty() ? NameOf(snapshot) : snapshot.tooltip);
    lines << (snapshot.statusSummary.isEmpty() ? SessionTabs::tr("Idle") : snapshot.statusSummary);
    if (session.HasUnsavedChanges())
    {
        lines << SessionTabs::tr("Unsaved changes");
    }
    if (snapshot.errorCount > 0)
    {
        lines << SessionTabs::tr("%n parse error(s)", nullptr, static_cast<int>(snapshot.errorCount));
    }
    if (const std::size_t dropped = session.NetworkDroppedBytes(); dropped > 0)
    {
        lines << SessionTabs::tr("%1 bytes dropped. %2")
                     .arg(
                         QLocale::system().toString(static_cast<qlonglong>(dropped)),
                         LogSession::NetworkDropExplanation()
                     );
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace

SessionTabs::SessionTabs(WindowServices services, QWidget *parent)
    : QTabWidget(parent), mServices(std::move(services)), mTimeZone(logapp::LoadSystemTimeZone())
{
    setTabsClosable(true);
    setMovable(true);
    setDocumentMode(true);
    setUsesScrollButtons(true);
    setElideMode(Qt::ElideRight);
    setAccessibleName(tr("Session Tabs"));

    QTabBar *const strip = tabBar();
    strip->setFocusPolicy(Qt::ClickFocus);
    strip->setContextMenuPolicy(Qt::CustomContextMenu);
    strip->installEventFilter(this);
    connect(strip, &QWidget::customContextMenuRequested, this, &SessionTabs::ShowTabMenu);
    // The editor is placed over its tab and would stay behind.
    connect(strip, &QTabBar::tabMoved, this, &SessionTabs::CancelRename);
    connect(this, &QTabWidget::currentChanged, this, &SessionTabs::OnCurrentChanged);

    AddTab();
}

SessionTabs::~SessionTabs()
{
    // Nothing may react to the sessions and tabs that go away one after another.
    disconnect();
    for (const LogSession *const session : Sessions())
    {
        session->disconnect(this);
        session->Loader()->ResetForNewSource();
    }
}

LogSession *SessionTabs::AddTab(bool select, SessionInstanceId id)
{
    auto *const session =
        new LogSession(mServices.settings, mServices.theme, mServices.history, this, mServices.loggers, id);
    session->Model()->SetTimeZone(mTimeZone);
    session->Loader()->SetTemplates(mServices.templates);
    auto *const view = new LogSessionView(session, mServices.theme);
    connect(session, &LogSession::presentationChanged, this, [this, session] { RefreshTab(session); });

    const int index = addTab(view, {});
    RefreshTab(session);
    emit tabAdded(session, view);
    if (select)
    {
        setCurrentIndex(index);
    }
    return session;
}

void SessionTabs::RemoveTab(int index)
{
    LogSessionView *const view = ViewAt(index);
    if (view == nullptr || count() < 2)
    {
        return;
    }
    LogSession *const session = view->Session();
    if (session == mRenamedSession)
    {
        CancelRename();
    }
    emit tabRemoving(session);
    session->disconnect(this);
    // This selects another tab if needed, so nothing shows the session any more when it stops.
    removeTab(index);
    UpdateStripVisibility();
    session->Loader()->ResetForNewSource();

    // A callback can still be waiting in the event loop.
    view->setParent(nullptr);
    view->deleteLater();
    session->deleteLater();
}

LogSession *SessionTabs::ActiveSession() const
{
    return ActiveView()->Session();
}

LogSessionView *SessionTabs::ActiveView() const
{
    return mActiveView;
}

LogSessionView *SessionTabs::ViewAt(int index) const
{
    return qobject_cast<LogSessionView *>(widget(index));
}

LogSession *SessionTabs::SessionAt(int index) const
{
    const LogSessionView *const view = ViewAt(index);
    return view != nullptr ? view->Session() : nullptr;
}

int SessionTabs::IndexOf(const LogSession *session) const
{
    const std::vector<LogSession *> sessions = Sessions();
    const auto found = std::ranges::find(sessions, session);
    return found != sessions.end() ? static_cast<int>(std::distance(sessions.begin(), found)) : -1;
}

std::vector<LogSession *> SessionTabs::Sessions() const
{
    std::vector<LogSession *> sessions;
    sessions.reserve(static_cast<std::size_t>(count()));
    for (int index = 0; index < count(); ++index)
    {
        sessions.push_back(SessionAt(index));
    }
    return sessions;
}

void SessionTabs::OnCurrentChanged()
{
    LogSessionView *const view = ViewAt(currentIndex());
    // Qt also reports a change when the selected tab is moved.
    if (view == nullptr || view == mActiveView)
    {
        return;
    }
    if (!mActiveView.isNull())
    {
        // Go back to what had the focus when this tab was last used.
        QWidget *const lastFocus = view->focusWidget();
        (lastFocus != nullptr ? lastFocus : view->TableView())->setFocus(Qt::OtherFocusReason);
    }
    mActiveView = view;
    emit activeTabChanged();
}

void SessionTabs::RefreshTab(const LogSession *session)
{
    const int index = IndexOf(session);
    if (index < 0)
    {
        return;
    }
    const SessionPresentationSnapshot snapshot = session->PresentationSnapshot();
    setTabText(index, logapp::LiteralMenuText(TabTitle(*session, snapshot)));
    setTabToolTip(index, TabToolTip(*session, snapshot));
    UpdateStripVisibility();
}

void SessionTabs::UpdateStripVisibility()
{
    const LogSession *const session = SessionAt(0);
    const bool onlyBlank = count() == 1 && session->IsBlank() && !session->HasUnsavedChanges() &&
                           session->PresentationSnapshot().shortLabel.isEmpty();
    tabBar()->setVisible(!mRenameEditor.isNull() || !onlyBlank);
}

void SessionTabs::SetHeader(QWidget *header)
{
    mHeader = header;
    mPages = findChild<QStackedWidget *>(QString(), Qt::FindDirectChildrenOnly);
    const bool wasHidden = header->isHidden();
    header->setParent(this);
    header->setHidden(wasHidden);
    header->installEventFilter(this);
    mPages->installEventFilter(this);
    PlaceHeader();
}

void SessionTabs::PlaceHeader()
{
    if (mHeader.isNull() || mPages.isNull())
    {
        return;
    }
    const int height = mHeader->isHidden() ? 0 : mHeader->sizeHint().height();
    // The pages fill what the margins of their container leave over.
    mPages->setContentsMargins(0, height, 0, 0);
    mHeader->setGeometry(mPages->x(), mPages->y(), mPages->width(), height);
    mHeader->raise();
}

void SessionTabs::SelectNeighbor(int offset)
{
    setCurrentIndex((currentIndex() + offset + count()) % count());
}

void SessionTabs::ShowTabMenu(const QPoint &position)
{
    const int index = tabBar()->tabAt(position);
    if (index < 0)
    {
        return;
    }
    QMenu menu(this);
    QAction *const rename = menu.addAction(tr("Rename Tab"));
    rename->setShortcut(QKeySequence(Qt::Key_F2));
    if (menu.exec(tabBar()->mapToGlobal(position)) == rename)
    {
        StartRename(index);
    }
}

void SessionTabs::StartRename(int index)
{
    LogSession *const session = SessionAt(index);
    if (session == nullptr)
    {
        return;
    }
    if (!mRenameEditor.isNull() && session == mRenamedSession)
    {
        mRenameEditor->setFocus(Qt::OtherFocusReason);
        mRenameEditor->selectAll();
        return;
    }
    CancelRename();

    QTabBar *const strip = tabBar();
    if (strip->isHidden())
    {
        // The tab has no size before the layout knows about the strip.
        strip->show();
        QCoreApplication::sendPostedEvents(this, QEvent::LayoutRequest);
    }
    mRenamedSession = session;
    const QString customName = session->CustomTabLabel();
    mRenameSeed = customName.isEmpty() ? NameOf(session->PresentationSnapshot()) : customName;
    mRenameEditor = new QLineEdit(strip);
    mRenameEditor->setObjectName(QStringLiteral("tabRenameEditor"));
    mRenameEditor->setMaxLength(LogSession::MAX_TAB_LABEL_LENGTH);
    mRenameEditor->setFont(strip->font());
    mRenameEditor->setText(mRenameSeed);
    mRenameEditor->setGeometry(strip->tabRect(index));
    mRenameEditor->setClearButtonEnabled(true);
    mRenameEditor->installEventFilter(this);
    connect(mRenameEditor.data(), &QLineEdit::editingFinished, this, [this] { FinishRename(true); });
    mRenameEditor->show();
    mRenameEditor->setFocus(Qt::OtherFocusReason);
    mRenameEditor->selectAll();
}

void SessionTabs::CancelRename()
{
    FinishRename(false);
}

void SessionTabs::FinishRename(bool accept)
{
    // Hiding the editor takes its focus away, which would finish the renaming once more.
    QLineEdit *const editor = std::exchange(mRenameEditor, nullptr);
    if (editor == nullptr)
    {
        return;
    }
    editor->disconnect();
    editor->hide();
    editor->deleteLater();
    if (accept && !mRenamedSession.isNull() && editor->text() != mRenameSeed)
    {
        mRenamedSession->SetCustomTabLabel(editor->text().trimmed());
    }
    UpdateStripVisibility();
}

bool SessionTabs::eventFilter(QObject *watched, QEvent *event)
{
    if (!mHeader.isNull() && (watched == mHeader || watched == mPages))
    {
        switch (event->type())
        {
        case QEvent::ShowToParent:
        case QEvent::HideToParent:
        case QEvent::LayoutRequest:
        case QEvent::Resize:
        case QEvent::Move:
            PlaceHeader();
            break;
        default:
            break;
        }
        return QTabWidget::eventFilter(watched, event);
    }
    if (event->type() != QEvent::KeyPress && event->type() != QEvent::ShortcutOverride)
    {
        return QTabWidget::eventFilter(watched, event);
    }
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast): the type of the event was checked above.
    const auto *const keyEvent = static_cast<const QKeyEvent *>(event);
    const bool pressed = event->type() == QEvent::KeyPress;
    const int key = keyEvent->key();
    if (watched == tabBar() && key == Qt::Key_F2 && keyEvent->modifiers() == Qt::NoModifier)
    {
        // Accepting the override keeps the shortcut of the anchors away.
        event->accept();
        if (pressed)
        {
            StartRename(currentIndex());
        }
        return true;
    }
    if (pressed && watched == mRenameEditor && (key == Qt::Key_Escape || key == Qt::Key_Return || key == Qt::Key_Enter))
    {
        FinishRename(key != Qt::Key_Escape);
        return true;
    }
    return QTabWidget::eventFilter(watched, event);
}
