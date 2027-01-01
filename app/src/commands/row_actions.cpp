#include "commands/row_actions.hpp"

#include "commands/filter_controller.hpp"
#include "docks/anchors_dock.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "support/disabled_reason.hpp"
#include "theme/anchor_colors.hpp"
#include "theme/theme_control.hpp"
#include "views/goto_navigator.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QEvent>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QList>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPoint>
#include <QStyle>
#include <QTextEdit>
#include <QWidget>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace
{

/** Whether F4 means something to a widget, or would interrupt the user while typing. */
bool UsesFunctionKeys(const QWidget *widget)
{
    return qobject_cast<const QLineEdit *>(widget) != nullptr || qobject_cast<const QTextEdit *>(widget) != nullptr ||
           qobject_cast<const QPlainTextEdit *>(widget) != nullptr ||
           qobject_cast<const QAbstractSpinBox *>(widget) != nullptr ||
           qobject_cast<const QComboBox *>(widget) != nullptr;
}

} // namespace

RowActions::RowActions(FilterController *filters, AnchorsDock *dock, const ThemeControl &theme, QWidget *window)
    : QObject(window),
      mFilters(filters),
      mDock(dock),
      mTheme(&theme),
      mWindow(window),
      mColorMenu(new QMenu(tr("Set &Color"), window)),
      mClearAll(new QAction(tr("C&lear All Anchors"), this)),
      mUndoRemoval(new QAction(tr("&Undo Remove Anchors"), this))
{
    window->installEventFilter(this);

    mColorMenu->setObjectName(QStringLiteral("menuAnchorColor"));
    const QList<QAction *> colors = logapp::AppendAnchorColors(mColorMenu, theme, std::nullopt);
    for (int color = 0; color < colors.size(); ++color)
    {
        QAction *const entry = colors[color];
        entry->setObjectName(QStringLiteral("actionAnchorColor%1").arg(color + 1));
        entry->setToolTip(tr("Anchor the selected rows in color %1.").arg(color + 1));
        entry->setShortcut(QKeySequence(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + color)));
        window->addAction(entry);
        connect(entry, &QAction::triggered, this, [this, color] {
            if (!mView.isNull())
            {
                mView->TableView()->AnchorSelection(color);
            }
        });
    }

    mEditNote = AddAction(tr("Edit &Note\u2026"), QKeySequence(Qt::Key_F4));
    mEditNote->setObjectName(QStringLiteral("actionEditRowAnchorNote"));
    mEditNote->setToolTip(tr("Edit the note of the current anchor."));
    connect(mEditNote, &QAction::triggered, this, &RowActions::EditCurrentNote);

    mRemove = AddAction(tr("&Remove"), QKeySequence(Qt::CTRL | Qt::Key_9));
    mRemove->setObjectName(QStringLiteral("actionRemoveAnchor"));
    mRemove->setToolTip(tr("Remove the anchors of the selected rows."));
    connect(mRemove, &QAction::triggered, this, &RowActions::RemoveFromSelection);

    const auto addJump = [this](const QString &text, const QKeySequence &shortcut, bool forward) {
        QAction *const jump = AddAction(text, shortcut);
        connect(jump, &QAction::triggered, this, [this, forward] {
            if (!mView.isNull())
            {
                mView->Navigator().JumpToAnchor(forward);
            }
        });
        return jump;
    };
    mNext = addJump(tr("Ne&xt Anchor"), QKeySequence(Qt::Key_F8), true);
    mNext->setObjectName(QStringLiteral("actionNextAnchor"));
    mPrevious = addJump(tr("&Previous Anchor"), QKeySequence(Qt::SHIFT | Qt::Key_F8), false);
    mPrevious->setObjectName(QStringLiteral("actionPreviousAnchor"));

    mClearAll->setObjectName(QStringLiteral("actionClearAllAnchors"));
    mClearAll->setToolTip(tr("Remove every anchor of this tab, with its note."));
    connect(mClearAll, &QAction::triggered, this, [this] {
        if (!mSession.isNull())
        {
            mSession->AnchorRemovals()->RemoveAll();
        }
    });
    mUndoRemoval->setObjectName(QStringLiteral("actionUndoRemoveAnchors"));
    mUndoRemoval->setToolTip(tr("Bring back the anchors that were removed last, with their notes."));
    // A text field with the focus takes the key for its own undo.
    mUndoRemoval->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Z));
    window->addAction(mUndoRemoval);
    connect(mUndoRemoval, &QAction::triggered, this, &RowActions::UndoRemoval);
    RefreshActions();
}

void RowActions::FillAnchorsMenu(QMenu *menu)
{
    menu->addMenu(mColorMenu);
    menu->addAction(mEditNote);
    menu->addAction(mRemove);
    menu->addSeparator();
    menu->addAction(mNext);
    menu->addAction(mPrevious);
    menu->addSeparator();
    menu->addAction(mClearAll);
    menu->addAction(mUndoRemoval);
    connect(menu, &QMenu::aboutToShow, this, &RowActions::ShowStateOfSelection);
    // A shortcut says in the status bar why it cannot do anything, so the entries are only off while the menu is open.
    connect(menu, &QMenu::aboutToHide, this, [this] {
        for (QAction *const entry : {mColorMenu->menuAction(), mEditNote, mRemove, mNext, mPrevious})
        {
            logapp::SetDisabledReason(entry, {});
        }
    });
}

void RowActions::ShowStateOfSelection()
{
    const bool hasTab = !mSession.isNull() && !mView.isNull();
    const AnchorManager *const anchors = hasTab ? mSession->Anchors() : nullptr;
    const bool hasAnchors = hasTab && !anchors->Empty();
    std::optional<std::uint8_t> current;
    bool canRemove = false;
    if (hasAnchors)
    {
        if (const int row = mView->SourceRowOf(mView->TableView()->currentIndex()); row >= 0)
        {
            current = mSession->Model()->Anchors().ColorOf(row);
        }
        canRemove = std::ranges::any_of(mView->TableView()->AnchorKeysForSelection(), [anchors](const auto &key) {
            return anchors->ColorFor(key).has_value();
        });
    }
    const auto enableIf = [](QAction *action, bool enabled, const QString &reason) {
        logapp::SetDisabledReason(action, enabled ? QString() : reason);
    };
    enableIf(
        mColorMenu->menuAction(),
        hasTab && mView->TableView()->selectionModel()->hasSelection(),
        tr("Select a row first.")
    );
    enableIf(
        mEditNote,
        current.has_value() || mDock->isAncestorOf(QApplication::focusWidget()),
        tr("The current row has no anchor.")
    );
    enableIf(mRemove, canRemove, tr("No selected row has an anchor."));
    enableIf(mNext, hasAnchors, tr("There are no anchors."));
    enableIf(mPrevious, hasAnchors, tr("There are no anchors."));

    const QList<QAction *> colors = mColorMenu->actions();
    const int iconSize = mColorMenu->style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, mColorMenu);
    for (qsizetype color = 0; color < colors.size(); ++color)
    {
        const auto slot = static_cast<std::uint8_t>(color);
        colors[color]->setIcon(logapp::AnchorColorIcon(*mTheme, slot, iconSize));
        colors[color]->setChecked(current == slot);
    }
}

void RowActions::UndoRemoval()
{
    if (!mSession.isNull())
    {
        mSession->AnchorRemovals()->Undo();
    }
}

void RowActions::RemoveFromSelection()
{
    if (!mSession.isNull() && !mView.isNull())
    {
        mSession->AnchorRemovals()->Remove(mView->TableView()->AnchorKeysForSelection());
    }
}

void RowActions::RefreshActions()
{
    const bool hasAnchors = !mSession.isNull() && !mSession->Anchors()->Empty();
    logapp::SetDisabledReason(mClearAll, hasAnchors ? QString() : tr("There are no anchors."));
    const bool canUndo = !mSession.isNull() && mSession->AnchorRemovals()->CanUndo();
    logapp::SetDisabledReason(mUndoRemoval, canUndo ? QString() : tr("No anchors were removed."));
}

QAction *RowActions::AddAction(const QString &text, const QKeySequence &shortcut)
{
    auto *const action = new QAction(text, this);
    action->setShortcut(shortcut);
    mWindow->addAction(action);
    return action;
}

void RowActions::Bind(LogSession *session, LogSessionView *view)
{
    mConnections.Clear();
    mSession = session;
    mView = view;
    if (session != nullptr && view != nullptr)
    {
        mConnections +=
            connect(view->TableView(), &QWidget::customContextMenuRequested, this, &RowActions::ShowRowMenu);
        const AnchorManager *const anchors = session->Anchors();
        mConnections += connect(anchors, &AnchorManager::anchorChanged, this, &RowActions::RefreshActions);
        mConnections += connect(anchors, &AnchorManager::anchorsReset, this, &RowActions::RefreshActions);
        mConnections += connect(session->AnchorRemovals(), &RemovedAnchors::changed, this, &RowActions::RefreshActions);
    }
    RefreshActions();
}

bool RowActions::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::ShortcutOverride)
    {
        // Accepting the event gives the key to the widget with the focus. The dock is left out, because the shortcut
        // edits the note of the anchor that is selected there.
        const auto *const keyEvent =
            static_cast<const QKeyEvent *>(event); // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
        const QWidget *const focused = QApplication::focusWidget();
        if (keyEvent->key() == Qt::Key_F4 && keyEvent->modifiers() == Qt::NoModifier && UsesFunctionKeys(focused) &&
            !mDock->isAncestorOf(focused))
        {
            event->accept();
            return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

void RowActions::ShowRowMenu(const QPoint &position)
{
    if (mView.isNull())
    {
        return;
    }
    const LogTableView *const table = mView->TableView();
    const QModelIndex cell = table->indexAt(position);
    const int sourceRow = mView->SourceRowOf(cell);
    if (sourceRow < 0)
    {
        return;
    }
    // The menu acts on the selection, so the row under the pointer has to be part of it.
    if (QItemSelectionModel *const selection = table->selectionModel(); !selection->isRowSelected(cell.row()))
    {
        selection->select(cell, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    }
    // Copy Cell takes the current cell.
    table->selectionModel()->setCurrentIndex(cell, QItemSelectionModel::NoUpdate);
    if (QMenu *const menu = CreateRowMenu(sourceRow, cell.column()); menu != nullptr)
    {
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->popup(table->viewport()->mapToGlobal(position));
    }
}

void RowActions::PutFirstInRowMenu(const QList<QAction *> &actions)
{
    mFirstInRowMenu = actions;
}

QMenu *RowActions::CreateRowMenu(int sourceRow, int column)
{
    if (mSession.isNull() || mView.isNull() || sourceRow < 0 || sourceRow >= mSession->Model()->rowCount())
    {
        return nullptr;
    }
    auto *const menu = new QMenu(mView->TableView());
    menu->addActions(mFirstInRowMenu);
    menu->addAction(tr("Show Record Details"), this, [this, view = mView] {
        if (!view.isNull())
        {
            emit detailsRequested(view->TableView()->currentIndex());
        }
    });
    mFilters->AppendValueEntries(menu, sourceRow, column);
    mFilters->AppendTimeEntries(menu, sourceRow);
    menu->addSeparator();
    AppendAnchorEntries(menu, sourceRow);
    return menu;
}

void RowActions::AppendAnchorEntries(QMenu *menu, int sourceRow)
{
    QMenu *const anchorMenu = menu->addMenu(tr("Anchor"));
    LogTableView *const table = mView->TableView();
    const std::optional<AnchorManager::Key> key = mSession->Model()->Anchors().KeyOf(sourceRow);
    const auto current = key.has_value() ? mSession->Anchors()->ColorFor(*key) : std::nullopt;

    // The shortcuts are not shown here, because Qt would then find two actions with the same shortcut.
    const QList<QAction *> colors = logapp::AppendAnchorColors(anchorMenu, *mTheme, current);
    for (int color = 0; color < colors.size(); ++color)
    {
        connect(colors[color], &QAction::triggered, table, [table, color] { table->AnchorSelection(color); });
    }

    anchorMenu->addSeparator();
    QAction *const editNote = anchorMenu->addAction(tr("Edit Note\u2026"));
    const QString reason = current.has_value() ? QString() : tr("The current row has no anchor.");
    logapp::SetDisabledReason(editNote, reason);
    anchorMenu->setToolTipsVisible(true);
    if (key.has_value())
    {
        // The key stays with the row. The position changes when a live tail drops old rows while the menu is open.
        connect(editNote, &QAction::triggered, this, [this, anchor = *key] { EditNote(anchor); });
    }
    QAction *const remove = anchorMenu->addAction(tr("Remove"));
    logapp::SetDisabledReason(remove, reason);
    connect(remove, &QAction::triggered, this, &RowActions::RemoveFromSelection);
}

void RowActions::EditCurrentNote()
{
    const QWidget *const focused = QApplication::focusWidget();
    if (mDock->isAncestorOf(focused))
    {
        mDock->BeginEditingCurrentNote();
        return;
    }
    if (mSession.isNull() || mView.isNull() || UsesFunctionKeys(focused))
    {
        return;
    }
    const int sourceRow = mView->SourceRowOf(mView->TableView()->currentIndex());
    if (sourceRow < 0)
    {
        mSession->ShowStatus(tr("No row is currently selected."));
        return;
    }
    if (const auto key = mSession->Model()->Anchors().KeyOf(sourceRow); key.has_value())
    {
        EditNote(*key);
    }
    else
    {
        mSession->ShowStatus(tr("Row is not anchored."));
    }
}

void RowActions::EditNote(const AnchorManager::Key &key)
{
    if (mSession.isNull())
    {
        return;
    }
    const QPointer<LogSession> session = mSession;
    AnchorManager *const anchors = session->Anchors();
    if (!anchors->ColorFor(key).has_value())
    {
        session->ShowStatus(tr("Row is not anchored."));
        return;
    }

    QInputDialog dialog(mWindow);
    dialog.setWindowTitle(tr("Anchor Note"));
    dialog.setLabelText(tr("&Note for this anchor:"));
    dialog.setInputMode(QInputDialog::TextInput);
    dialog.setTextValue(QString::fromStdString(anchors->NoteFor(key).value_or(std::string())));
    if (auto *const field = dialog.findChild<QLineEdit *>(); field != nullptr)
    {
        // This counts characters and the limit counts bytes, so a long note can still be cut below.
        field->setMaxLength(static_cast<int>(AnchorManager::MAX_NOTE_BYTES));
    }
    if (dialog.exec() != QDialog::Accepted || session.isNull())
    {
        return;
    }
    const QString note = dialog.textValue();
    if (!anchors->SetAnchorNote(key, note.toStdString()))
    {
        // The text is the same, or the anchor has gone in the meantime, for example with a row that a live tail
        // dropped.
        if (!anchors->ColorFor(key).has_value())
        {
            session->ShowStatus(tr("Anchor was removed while the note editor was open; note discarded."));
        }
        return;
    }
    if ((key.locator.empty() || session->Model()->Anchors().IsStream(key.locator)) && !note.trimmed().isEmpty())
    {
        session->ShowStatus(tr("Note stored for this session -- streaming anchors are not persisted across sessions."));
        return;
    }
    if (const auto stored = anchors->NoteFor(key);
        stored.has_value() && std::cmp_less(stored->size(), note.toUtf8().size()))
    {
        session->ShowStatus(
            tr("Note truncated to %1 bytes.").arg(static_cast<qulonglong>(AnchorManager::MAX_NOTE_BYTES))
        );
    }
}
