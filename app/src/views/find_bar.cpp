#include "views/find_bar.hpp"

#include "session/find_matches.hpp"
#include "session/log_session.hpp"
#include "theme/icon_loader.hpp"
#include "views/find_record_widget.hpp"

#include <QEvent>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QPalette>
#include <QShortcut>
#include <QSize>
#include <QToolButton>

namespace logapp
{

namespace
{

/** The button is as small as the one of a panel. */
constexpr int CLOSE_ICON_PX = 12;
constexpr int RIGHT_MARGIN = 6;

} // namespace

FindBar::FindBar(QWidget *parent)
    : QWidget(parent), mWidget(new FindRecordWidget(this)), mCloseButton(new QToolButton(this))
{
    setObjectName(QStringLiteral("findBar"));
    setAccessibleName(tr("Find Bar"));
    hide();

    mCloseButton->setObjectName(QStringLiteral("findClose"));
    mCloseButton->setAutoRaise(true);
    mCloseButton->setIconSize(QSize(CLOSE_ICON_PX, CLOSE_ICON_PX));
    mCloseButton->setToolTip(tr("Close (Esc)"));
    mCloseButton->setAccessibleName(tr("Close Find Bar"));
    RefreshCloseIcon();

    auto *const line = new QHBoxLayout(this);
    line->setContentsMargins(0, 0, RIGHT_MARGIN, 0);
    line->setSpacing(0);
    // In a wide window, the arrows stay near the text that they belong to.
    line->addWidget(mWidget, 1);
    line->addStretch(1);
    line->addWidget(mCloseButton);

    connect(mCloseButton, &QToolButton::clicked, this, &FindBar::closeRequested);
    connect(mWidget, &FindRecordWidget::dismissed, this, &FindBar::closeRequested);
    // The button is not a part of the widget, which handles Escape for everything else in the bar.
    auto *const escape = new QShortcut(QKeySequence(Qt::Key_Escape), mCloseButton);
    escape->setContext(Qt::WidgetShortcut);
    connect(escape, &QShortcut::activated, this, &FindBar::closeRequested);
}

void FindBar::RevealAndFocus()
{
    show();
    mWidget->SetEditFocus();
}

void FindBar::Bind(LogSession *session)
{
    // A session that was deleted left its search behind in the bar, so an empty binding is never the same as before.
    if (session != nullptr && session == mBoundSession)
    {
        return;
    }
    if (!mBoundSession.isNull())
    {
        mBoundSession->Find().SetLastQuery(mWidget->Query());
    }
    mWidget->CancelPendingMatchCountRequest();
    mBoundSession = session;
    mWidget->RestoreQuery(session != nullptr ? session->Find().LastQuery() : FindQuery());
}

LogSession *FindBar::BoundSession() const noexcept
{
    return mBoundSession;
}

bool FindBar::event(QEvent *event)
{
    switch (event->type())
    {
    case QEvent::ShowToParent:
        emit revealed();
        break;
    case QEvent::HideToParent:
        emit closed();
        break;
    case QEvent::PaletteChange:
    case QEvent::DevicePixelRatioChange:
        RefreshCloseIcon();
        break;
    default:
        break;
    }
    return QWidget::event(event);
}

void FindBar::RefreshCloseIcon()
{
    const QColor color = palette().color(QPalette::Active, QPalette::WindowText);
    mCloseButton->setIcon(MakeThemedIcon(QStringLiteral(":/icons/x.svg"), color, CLOSE_ICON_PX, devicePixelRatioF()));
}

} // namespace logapp
