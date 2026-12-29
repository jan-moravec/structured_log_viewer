#include "support/content_window.hpp"

#include <QEvent>
#include <QPoint>
#include <QRect>
#include <QScreen>
#include <QScrollBar>
#include <QWidget>

#include <algorithm>

namespace
{
/** Leaves room for the window frame and the panels of the desktop. */
constexpr double MAX_SCREEN_FRACTION = 0.9;
} // namespace

namespace logapp
{

ContentScrollArea::ContentScrollArea(QWidget *parent)
    : QScrollArea(parent)
{
    setWidgetResizable(true);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
}

QSize ContentScrollArea::Extra() const
{
    const int frame = 2 * frameWidth();
    return {frame + verticalScrollBar()->sizeHint().width(), frame};
}

QSize ContentScrollArea::sizeHint() const
{
    return widget() != nullptr ? widget()->sizeHint() + Extra() : QScrollArea::sizeHint();
}

QSize ContentScrollArea::minimumSizeHint() const
{
    QSize size = QScrollArea::minimumSizeHint();
    if (widget() != nullptr)
    {
        size.setWidth(widget()->minimumSizeHint().width() + Extra().width());
    }
    return size;
}

bool ContentScrollArea::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == widget() && event->type() == QEvent::LayoutRequest)
    {
        updateGeometry();
    }
    return QScrollArea::eventFilter(watched, event);
}

void FitToContent(QWidget &window, QSize comfortable)
{
    // Use the owner's screen: on the first show the window may still be on another one.
    const QWidget *const owner = window.parentWidget() != nullptr ? window.parentWidget()->window() : nullptr;
    const QScreen *const screen = owner != nullptr ? owner->screen() : window.screen();
    if (screen == nullptr)
    {
        return;
    }
    const QRect available = screen->availableGeometry();
    const QSize size = window.sizeHint()
                           .expandedTo(comfortable)
                           .boundedTo((available.size().toSizeF() * MAX_SCREEN_FRACTION).toSize())
                           .expandedTo(window.minimumSizeHint());
    window.resize(size);

    const int frameExtra = window.frameGeometry().height() - window.geometry().height();
    // On X11 the position is still the origin here, as the window manager has not placed the window yet.
    QPoint wanted = window.pos();
    if (owner != nullptr)
    {
        wanted = owner->frameGeometry().center() - QPoint(size.width() / 2, (size.height() + frameExtra) / 2);
    }
    const int maxTop = available.bottom() - size.height() - frameExtra;
    const int maxLeft = available.right() - size.width();
    window.move(
        std::max(available.left(), std::min(wanted.x(), maxLeft)),
        std::max(available.top(), std::min(wanted.y(), maxTop))
    );
}

} // namespace logapp
