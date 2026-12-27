#include "support/keyboard_menu.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QContextMenuEvent>
#include <QEvent>
#include <QKeyEvent>
#include <QModelIndex>
#include <QObject>
#include <QRect>

namespace
{

/** Whether an event asks for a menu, and not at the position of the mouse. */
bool IsMenuRequest(QEvent *event)
{
    // NOLINTBEGIN(cppcoreguidelines-pro-type-static-cast-downcast): the type of the event says what it is
    if (event->type() == QEvent::ContextMenu)
    {
        return static_cast<const QContextMenuEvent *>(event)->reason() == QContextMenuEvent::Keyboard;
    }
    if (event->type() == QEvent::KeyPress)
    {
        const auto *const press = static_cast<const QKeyEvent *>(event);
        return press->key() == Qt::Key_Menu || (press->key() == Qt::Key_F10 && press->modifiers() == Qt::ShiftModifier);
    }
    // NOLINTEND(cppcoreguidelines-pro-type-static-cast-downcast)
    return false;
}

/** Belongs to a list and watches its events. */
class KeyboardMenu : public QObject
{
public:
    explicit KeyboardMenu(QAbstractItemView *list)
        : QObject(list), mList(list)
    {
        list->installEventFilter(this);
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched != mList || !IsMenuRequest(event))
        {
            return QObject::eventFilter(watched, event);
        }
        // Some platforms send both the key and the request.
        const QModelIndex current = mList->currentIndex();
        if (current.isValid() && QApplication::activePopupWidget() == nullptr)
        {
            mList->scrollTo(current);
            const QRect cell = mList->visualRect(current).intersected(mList->viewport()->rect());
            emit mList->customContextMenuRequested(cell.center());
        }
        return true;
    }

private:
    QAbstractItemView *mList;
};

} // namespace

namespace logapp
{

void OpenMenuWithKeys(QAbstractItemView *list)
{
    new KeyboardMenu(list);
}

} // namespace logapp
