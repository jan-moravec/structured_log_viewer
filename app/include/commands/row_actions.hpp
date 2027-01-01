/**
 * @brief What the user can do with the rows of the table: the row menu, and the shortcuts for anchors.
 *
 * An anchor marks a row with a color and an optional note. RowActions adds the anchor shortcuts to a window, asks for
 * notes and creates the menu of a row. AnchorManager stores the anchors of a tab, and AnchorsDock lists them.
 */
#pragma once

#include "models/anchor_manager.hpp"
#include "support/scoped_connections.hpp"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

class QAction;
class QEvent;
class QKeySequence;
class QMenu;
class QModelIndex;
class QPoint;
class QWidget;

namespace logapp
{

class AnchorsDock;
class FilterController;
class LogSession;
class LogSessionView;
class ThemeControl;

/** @brief The row menu and the anchor shortcuts of a window. */
class RowActions : public QObject
{
    Q_OBJECT

public:
    /** @brief Creates the actions and adds them to the window. The filters add their entries to the row menu. */
    RowActions(FilterController *filters, AnchorsDock *dock, const ThemeControl &theme, QWidget *window);

    /** @brief Acts on the rows of a tab until the next call. */
    void Bind(LogSession *session, LogSessionView *view);

    /** @brief Fills the Anchors menu, whose entries are the actions with the shortcuts. */
    void FillAnchorsMenu(QMenu *menu);

    /** @brief Brings the anchors back that were removed last. */
    void UndoRemoval();

    /** @brief The command that does the same, for a second menu. */
    [[nodiscard]] QAction *UndoRemovalAction() const noexcept
    {
        return mUndoRemoval;
    }

    /** @brief Makes the menu of a row begin with actions of the window, such as Copy. */
    void PutFirstInRowMenu(const QList<QAction *> &actions);

    /**
     * @brief Creates the menu of a row. The caller deletes it. Returns null if there is no such row in the model.
     *
     * @param column The column of the cell that was clicked. Without one, the menu offers nothing for a value.
     */
    [[nodiscard]] QMenu *CreateRowMenu(int sourceRow, int column = -1);

    /** @brief Shows the menu for the row at a position in the table. A row that is not selected becomes the selection.
     */
    void ShowRowMenu(const QPoint &position);

    /** @brief Leaves F4 to a text field, a spin box or a list that has the focus. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /** @brief The user wants to see all fields of a row, given by its position in the table. */
    void detailsRequested(const QModelIndex &row);

private:
    /** @brief Adds an action to the window, so that its shortcut works without a menu. */
    QAction *AddAction(const QString &text, const QKeySequence &shortcut);

    /** @brief Checks the color of the current row, and turns off what the selection has no use for. */
    void ShowStateOfSelection();

    void AppendAnchorEntries(QMenu *menu, int sourceRow);

    /** @brief Removes the anchors of the selected rows. */
    void RemoveFromSelection();

    /** @brief Enables the entries for all anchors if there is something to remove or to bring back. */
    void RefreshActions();

    /** @brief Edits the note of the selected row, or of the selected anchor if the dock has the focus. */
    void EditCurrentNote();
    void EditNote(const AnchorManager::Key &key);

    FilterController *mFilters;
    AnchorsDock *mDock;
    const ThemeControl *mTheme;
    QWidget *mWindow;
    QList<QAction *> mFirstInRowMenu;
    QMenu *mColorMenu;
    QAction *mEditNote = nullptr;
    QAction *mRemove = nullptr;
    QAction *mNext = nullptr;
    QAction *mPrevious = nullptr;
    QAction *mClearAll;
    QAction *mUndoRemoval;

    QPointer<LogSession> mSession;
    QPointer<LogSessionView> mView;
    ScopedConnections mConnections;
};

} // namespace logapp
