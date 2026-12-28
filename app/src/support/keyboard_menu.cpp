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

/** Returns an index, or the first cell of its row that is shown if its own column is hidden. */
QModelIndex ShownCell(const QAbstractItemView &list, const QModelIndex &index)
{
    if (!index.isValid() || !list.visualRect(index).isEmpty())
    {
        return index;
    }
    // A hidden cell has no rectangle. The menu would open at the top of the list, and so for another row.
    for (int column = 0; column < index.model()->columnCount(); ++column)
    {
        if (const QModelIndex cell = index.siblingAtColumn(column); !list.visualRect(cell).isEmpty())
        {
            return cell;
        }
    }
    return index;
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
        if (watched != mList || !logapp::IsMenuRequest(event))
        {
            return QObject::eventFilter(watched, event);
        }
        // Some platforms send both the key and the request.
        const QModelIndex current = ShownCell(*mList, mList->currentIndex());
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

bool IsMenuRequest(const QEvent *event)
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

void OpenMenuWithKeys(QAbstractItemView *list)
{
    new KeyboardMenu(list);
}

} // namespace logapp
