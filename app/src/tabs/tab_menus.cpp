#include "tabs/tab_menus.hpp"

#include "session/log_session.hpp"
#include "support/disabled_reason.hpp"
#include "support/keyboard_menu.hpp"
#include "tabs/session_tabs.hpp"

#include <loglib/config/source_descriptor.hpp>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QKeySequence>
#include <QLatin1Char>
#include <QMenu>
#include <QPoint>
#include <QPointer>
#include <QStringList>
#include <QTabBar>
#include <QUrl>

#include <optional>
#include <utility>

namespace logapp
{

namespace
{

/** The files that a session shows, as the system writes paths. */
QStringList FilesOf(const LogSession &session)
{
    const std::optional<loglib::SourceDescriptor> &source = session.Source().Descriptor();
    QStringList files;
    if (source.has_value() && source->kind == loglib::SourceDescriptor::Kind::File)
    {
        for (const loglib::SourceLocator &locator : source->locators)
        {
            files.append(QDir::toNativeSeparators(QString::fromStdString(locator.path)));
        }
    }
    return files;
}

QAction *AddEntry(QMenu *menu, const QString &name, const QString &text)
{
    QAction *const entry = menu->addAction(text);
    entry->setObjectName(name);
    return entry;
}

/** Shows a key beside an entry. The action of the window listens to it, so the entry must not. */
QString WithKey(const QString &text, const QKeySequence &key)
{
    return text + QLatin1Char('\t') + key.toString(QKeySequence::NativeText);
}

} // namespace

TabMenus::TabMenus(SessionTabs *tabs, QList<QAction *> stripActions)
    : QObject(tabs), mTabs(tabs), mStripActions(std::move(stripActions))
{
    QTabBar *const strip = tabs->tabBar();
    strip->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(strip, &QWidget::customContextMenuRequested, this, &TabMenus::ShowMenuAt);
    strip->installEventFilter(this);
    // The strip is only as wide as its tabs. A click next to it reaches the tab widget.
    tabs->installEventFilter(this);
}

QMenu *TabMenus::CreateTabMenu(int index)
{
    LogSession *const session = mTabs->SessionAt(index);
    if (session == nullptr)
    {
        return nullptr;
    }
    // The tabs can move or go away while the menu is open, so the entries look for the session.
    const QPointer<LogSession> clicked = session;
    auto *const menu = new QMenu(mTabs);
    menu->setObjectName(QStringLiteral("tabMenu"));
    menu->setToolTipsVisible(true);

    const QAction *const rename =
        AddEntry(menu, QStringLiteral("actionRenameThisTab"), WithKey(tr("&Rename Tab"), QKeySequence(Qt::Key_F2)));
    connect(rename, &QAction::triggered, this, [this, clicked] { mTabs->StartRename(mTabs->IndexOf(clicked)); });
    const QAction *const clear = AddEntry(menu, QStringLiteral("actionClearThisTab"), tr("C&lear Tab"));
    connect(clear, &QAction::triggered, this, [this, clicked] {
        if (!clicked.isNull())
        {
            emit clearRequested(clicked);
        }
    });

    menu->addSeparator();
    AppendFileEntries(menu, session);

    menu->addSeparator();
    QList<LogSession *> others;
    QList<LogSession *> toTheRight;
    for (int i = 0; i < mTabs->count(); ++i)
    {
        if (i != index)
        {
            others.append(mTabs->SessionAt(i));
        }
        if (i > index)
        {
            toTheRight.append(mTabs->SessionAt(i));
        }
    }
    const auto addClose = [this, menu](const QString &name, const QString &text, const QList<LogSession *> &sessions) {
        QAction *const entry = AddEntry(menu, name, text);
        SetDisabledReason(entry, sessions.isEmpty() ? tr("There are no such tabs.") : QString());
        connect(entry, &QAction::triggered, this, [this, sessions] { emit closeRequested(sessions); });
    };
    addClose(
        QStringLiteral("actionCloseThisTab"), WithKey(tr("&Close"), QKeySequence(QStringLiteral("Ctrl+W"))), {session}
    );
    addClose(QStringLiteral("actionCloseOtherTabs"), tr("Close &Others"), others);
    addClose(QStringLiteral("actionCloseTabsToTheRight"), tr("Close &Tabs to the Right"), toTheRight);
    return menu;
}

void TabMenus::AppendFileEntries(QMenu *menu, const LogSession *session)
{
    const QStringList files = FilesOf(*session);
    QAction *const copy = AddEntry(menu, QStringLiteral("actionCopyPath"), tr("Copy &Path"));
    const QString reason = files.isEmpty() ? tr("This tab does not show a file.") : QString();
    SetDisabledReason(copy, reason);
    connect(copy, &QAction::triggered, this, [this, files] {
        QApplication::clipboard()->setText(files.join(QLatin1Char('\n')));
        emit statusMessage(tr("%n paths copied.", nullptr, static_cast<int>(files.size())));
    });

    QAction *const open = AddEntry(menu, QStringLiteral("actionOpenContainingFolder"), tr("Open Containing &Folder"));
    SetDisabledReason(open, reason);
    connect(open, &QAction::triggered, this, [this, files] {
        const QString folder = QFileInfo(files.front()).absolutePath();
        if (!QFileInfo::exists(folder) || !QDesktopServices::openUrl(QUrl::fromLocalFile(folder)))
        {
            emit statusMessage(tr("Could not open the folder %1.").arg(QDir::toNativeSeparators(folder)));
        }
    });
}

void TabMenus::ShowMenuAt(const QPoint &position)
{
    const QTabBar *const strip = mTabs->tabBar();
    QMenu *menu = CreateTabMenu(strip->tabAt(position));
    if (menu == nullptr)
    {
        menu = new QMenu(mTabs);
        menu->setObjectName(QStringLiteral("tabStripMenu"));
        menu->addActions(mStripActions);
    }
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->popup(strip->mapToGlobal(position));
}

bool TabMenus::eventFilter(QObject *watched, QEvent *event)
{
    // The tabs still send events while they are destroyed, when they can no longer be asked for their strip.
    if (!IsMenuRequest(event) && event->type() != QEvent::ContextMenu)
    {
        return QObject::eventFilter(watched, event);
    }
    const QTabBar *const strip = mTabs->tabBar();
    if (watched == strip && IsMenuRequest(event))
    {
        // Some platforms send both the key and the request.
        if (QApplication::activePopupWidget() == nullptr)
        {
            ShowMenuAt(strip->tabRect(strip->currentIndex()).center());
        }
        return true;
    }
    if (watched == mTabs && event->type() == QEvent::ContextMenu && strip->isVisible())
    {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-static-cast-downcast): the type of the event was checked above.
        const auto *const request = static_cast<const QContextMenuEvent *>(event);
        const QRect tabs = strip->geometry();
        const bool beside = request->pos().y() >= tabs.top() && request->pos().y() <= tabs.bottom();
        if (beside && request->reason() == QContextMenuEvent::Mouse)
        {
            ShowMenuAt(strip->mapFrom(mTabs, request->pos()));
            return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

} // namespace logapp
