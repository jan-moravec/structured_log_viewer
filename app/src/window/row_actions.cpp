#include "window/row_actions.hpp"

#include "docks/anchors_dock.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"
#include "views/log_table_view.hpp"
#include "window/filter_controller.hpp"

#include <loglib/config/anchor_entry.hpp>

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QComboBox>
#include <QEvent>
#include <QIcon>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPoint>
#include <QRectF>
#include <QStyle>
#include <QTextEdit>
#include <QWidget>

#include <cstddef>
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

/** Draws a square in one of the anchor colors. */
QIcon ColorIcon(const ThemeControl &theme, std::uint8_t color, int size)
{
    constexpr qreal BORDER = 0.5;
    constexpr qreal CORNER_RADIUS = 3.0;
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setBrush(theme.AnchorBrushFor(color, Qt::BackgroundRole));
    painter.setPen(QPen(theme.AnchorBrushFor(color, Qt::ForegroundRole).color(), 1));
    painter.drawRoundedRect(QRectF(BORDER, BORDER, size - 1, size - 1), CORNER_RADIUS, CORNER_RADIUS);
    painter.end();
    return {pixmap};
}

} // namespace

RowActions::RowActions(FilterController *filters, AnchorsDock *dock, ThemeControl *theme, QWidget *window)
    : QObject(window),
      mFilters(filters),
      mDock(dock),
      mTheme(theme),
      mWindow(window),
      mClearAll(new QAction(tr("Clear &All Anchors"), this)),
      mUndoRemoval(new QAction(tr("&Undo Remove Anchors"), this))
{
    window->installEventFilter(this);

    for (int color = 0; std::cmp_less(color, loglib::ANCHOR_PALETTE_SIZE); ++color)
    {
        const QKeySequence shortcut(Qt::CTRL | static_cast<Qt::Key>(Qt::Key_1 + color));
        connect(
            AddAction(tr("Anchor selection in colour %1").arg(color + 1), shortcut),
            &QAction::triggered,
            this,
            [this, color] {
                if (!mView.isNull())
                {
                    mView->TableView()->AnchorSelection(color);
                }
            }
        );
    }
    connect(
        AddAction(tr("Remove anchor from selection"), QKeySequence(Qt::CTRL | Qt::Key_0)),
        &QAction::triggered,
        this,
        &RowActions::RemoveFromSelection
    );
    const auto addJump = [this](const QString &text, const QKeySequence &shortcut, bool forward) {
        connect(AddAction(text, shortcut), &QAction::triggered, this, [this, forward] {
            if (!mView.isNull())
            {
                mView->JumpToAnchor(forward);
            }
        });
    };
    addJump(tr("Jump to next anchor"), QKeySequence(Qt::Key_F8), true);
    addJump(tr("Jump to previous anchor"), QKeySequence(Qt::SHIFT | Qt::Key_F8), false);

    QAction *const editNote = AddAction(tr("Edit anchor note on current row"), QKeySequence(Qt::Key_F4));
    editNote->setObjectName(QStringLiteral("actionEditRowAnchorNote"));
    connect(editNote, &QAction::triggered, this, &RowActions::EditCurrentNote);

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
    connect(mUndoRemoval, &QAction::triggered, this, &RowActions::UndoRemoval);
    RefreshActions();
}

void RowActions::FillEditMenu(QMenu *menu) const
{
    menu->addSeparator();
    menu->addAction(mUndoRemoval);
    menu->addAction(mClearAll);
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
    mClearAll->setEnabled(!mSession.isNull() && !mSession->Anchors()->Empty());
    mUndoRemoval->setEnabled(!mSession.isNull() && mSession->AnchorRemovals()->CanUndo());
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
    const QModelIndex row = table->indexAt(position);
    const int sourceRow = mView->SourceRowOf(row);
    if (sourceRow < 0)
    {
        return;
    }
    // The menu acts on the selection, so the row under the pointer has to be part of it.
    if (QItemSelectionModel *const selection = table->selectionModel(); !selection->isRowSelected(row.row()))
    {
        selection->select(row, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        selection->setCurrentIndex(row, QItemSelectionModel::NoUpdate);
    }
    if (QMenu *const menu = CreateRowMenu(sourceRow); menu != nullptr)
    {
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->popup(table->viewport()->mapToGlobal(position));
    }
}

QMenu *RowActions::CreateRowMenu(int sourceRow)
{
    if (mSession.isNull() || mView.isNull() || sourceRow < 0 || sourceRow >= mSession->Model()->rowCount())
    {
        return nullptr;
    }
    auto *const menu = new QMenu(mView->TableView());
    AppendAnchorEntries(menu, sourceRow);
    mFilters->AppendTimeEntries(menu, sourceRow);
    return menu;
}

void RowActions::AppendAnchorEntries(QMenu *menu, int sourceRow)
{
    if (mTheme == nullptr)
    {
        return;
    }
    QMenu *const anchorMenu = menu->addMenu(tr("Anchor"));
    LogTableView *const table = mView->TableView();
    const std::optional<AnchorManager::Key> key = mSession->Model()->Anchors().KeyOf(sourceRow);
    const auto current = key.has_value() ? mSession->Anchors()->ColorFor(*key) : std::nullopt;

    // The shortcuts are not shown here, because Qt would then find two actions with the same shortcut.
    const int iconSize = mWindow->style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, mWindow);
    for (std::size_t color = 0; color < loglib::ANCHOR_PALETTE_SIZE; ++color)
    {
        const auto slot = static_cast<std::uint8_t>(color);
        QAction *const entry =
            anchorMenu->addAction(ColorIcon(*mTheme, slot, iconSize), tr("Colour %1").arg(color + 1));
        entry->setCheckable(true);
        entry->setChecked(current == slot);
        connect(entry, &QAction::triggered, table, [table, color] { table->AnchorSelection(static_cast<int>(color)); });
    }

    anchorMenu->addSeparator();
    QAction *const editNote = anchorMenu->addAction(tr("Edit note…"));
    editNote->setEnabled(current.has_value());
    if (key.has_value())
    {
        // The key stays with the row. The position changes when a live tail drops old rows while the menu is open.
        connect(editNote, &QAction::triggered, this, [this, anchor = *key] { EditNote(anchor); });
    }
    QAction *const remove = anchorMenu->addAction(tr("Remove anchor"));
    remove->setEnabled(current.has_value());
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
    dialog.setWindowTitle(tr("Anchor note"));
    dialog.setLabelText(tr("Note for this anchor:"));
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
