#include "docks/anchors_dock.hpp"

#include "docks/session_bind_context.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "session/removed_anchors.hpp"
#include "support/keyboard_menu.hpp"
#include "theme/anchor_colors.hpp"
#include "theme/theme_control.hpp"
#include "views/log_session_view.hpp"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QList>
#include <QMenu>
#include <QModelIndex>
#include <QPoint>
#include <QPushButton>
#include <QScopeGuard>
#include <QShortcut>
#include <QStringBuilder>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QVariant>
#include <QWidget>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace logapp
{

namespace
{

/** The edge of a color square if there is no style to ask. */
constexpr int SWATCH_ICON_FALLBACK_PX = 14;

/** The columns of the list. */
constexpr int COLUMN_ANCHOR = 0;
constexpr int COLUMN_NOTE = 1;

[[nodiscard]] int SwatchIconPixels(const QWidget *widget)
{
    if (const QStyle *style = (widget != nullptr) ? widget->style() : QApplication::style(); style != nullptr)
    {
        const int metric = style->pixelMetric(QStyle::PM_SmallIconSize, nullptr, widget);
        if (metric > 0)
        {
            return metric;
        }
    }
    return SWATCH_ICON_FALLBACK_PX;
}

/** The key of an anchor as a value of Qt types. It is at file scope, because MSVC rejects a local key type in a set. */
struct AnchorKeyCarrier
{
    QString locator;
    qulonglong lineId = 0;

    friend bool operator==(const AnchorKeyCarrier &, const AnchorKeyCarrier &) noexcept = default;
};

struct AnchorKeyCarrierHash
{
    std::size_t operator()(const AnchorKeyCarrier &carrier) const noexcept
    {
        const std::size_t locatorHash = qHash(carrier.locator);
        const std::size_t lineIdHash = std::hash<qulonglong>{}(carrier.lineId);
        // Mixed as in boost::hash_combine.
        constexpr std::size_t GOLDEN_RATIO_HASH = 0x9E3779B9U;
        constexpr std::size_t LEFT_SHIFT = 6U;
        constexpr std::size_t RIGHT_SHIFT = 2U;
        return locatorHash ^
               (lineIdHash + GOLDEN_RATIO_HASH + (locatorHash << LEFT_SHIFT) + (locatorHash >> RIGHT_SHIFT));
    }
};

/** The roles that hold the key of the anchor of an item. */
constexpr int ANCHOR_KEY_LOCATOR_ROLE = Qt::UserRole + 1;
constexpr int ANCHOR_KEY_LINE_ID_ROLE = Qt::UserRole + 2;

/** Returns the anchor that an item stands for. */
[[nodiscard]] AnchorManager::Key KeyOf(const QTreeWidgetItem *item)
{
    return {
        .locator = item->data(COLUMN_ANCHOR, ANCHOR_KEY_LOCATOR_ROLE).toString().toStdString(),
        .lineId = item->data(COLUMN_ANCHOR, ANCHOR_KEY_LINE_ID_ROLE).toULongLong(),
    };
}

/** The name of the file of a path. QFileInfo keeps names that are not ASCII intact on Windows. */
[[nodiscard]] QString FilenameFromDisplayPath(const QString &displayPath)
{
    if (displayPath.isEmpty())
    {
        return {};
    }
    const QString filename = QFileInfo(displayPath).fileName();
    return filename.isEmpty() ? displayPath : filename;
}

/** Returns the path of a locator as it was written when the file was opened, or the locator if there is none. */
[[nodiscard]] QString DisplayPathForLocator(const LogSession *session, const std::string &locator)
{
    if (session == nullptr || locator.empty())
    {
        return QString::fromStdString(locator);
    }
    const auto &configurationSource = session->Source().Descriptor();
    if (!configurationSource.has_value())
    {
        return QString::fromStdString(locator);
    }
    const auto &entries = configurationSource->locators;
    for (const auto &entry : entries)
    {
        if (entry.key == locator)
        {
            return QString::fromStdString(entry.path);
        }
    }
    return QString::fromStdString(locator);
}

/** A note as it is saved, without line breaks and tabs. */
[[nodiscard]] QString SanitiseNote(const QString &raw)
{
    return QString::fromStdString(AnchorManager::SanitiseNote(raw.toStdString()));
}

/** The line number to show for an anchor, which counts from one. */
[[nodiscard]] std::uint64_t LineNumberOf(const LogModel *model, const std::string &locator, std::uint64_t lineId)
{
    return model != nullptr ? model->Anchors().LineNumberOf(locator, lineId) : lineId + 1;
}

/** The tooltip of an entry. It is here once, so that filling the list and changing one entry give the same text. */
[[nodiscard]] QString BuildAnchorTooltipHtml(
    std::uint8_t colorIndex, std::uint64_t lineNumber, const QString &displayPath, const QString &noteText
)
{
    const QString escapedDisplayPath = displayPath.toHtmlEscaped();
    const QString escapedNote = noteText.toHtmlEscaped();
    // With the context of the dock, like its other texts.
    const QString tooltipBody =
        escapedDisplayPath.isEmpty()
            ? AnchorsDock::tr("Anchor #%1, line %2").arg(colorIndex + 1).arg(lineNumber)
            : AnchorsDock::tr("Anchor #%1, line %2<br/>%3").arg(colorIndex + 1).arg(lineNumber).arg(escapedDisplayPath);
    const QString tooltipBodyWithNote =
        escapedNote.isEmpty() ? tooltipBody : AnchorsDock::tr("%1<br/>Note: %2").arg(tooltipBody, escapedNote);
    return QStringLiteral("<qt>%1</qt>").arg(tooltipBodyWithNote);
}

/** Keeps the anchor column from being edited. An item is editable as a whole, so the column cannot say it itself. */
class NoEditDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QWidget *createEditor(
        QWidget * /*parent*/, const QStyleOptionViewItem & /*option*/, const QModelIndex & /*index*/
    ) const override
    {
        return nullptr;
    }
};

/** Fills the anchor column of an item and both tooltips. The note column is left alone, because it may be being edited.
 */
void PopulateAnchorCellForEntry(
    QTreeWidgetItem *item,
    const loglib::AnchorEntry &entry,
    const LogModel *model,
    const LogSession *session,
    const ThemeControl &theme,
    int swatchPx
)
{
    const QString displayPath = DisplayPathForLocator(session, entry.pathKey);
    const QString filename = FilenameFromDisplayPath(displayPath);
    const std::uint64_t lineNumber = LineNumberOf(model, entry.pathKey, entry.lineId);
    const QString label = filename.isEmpty() ? AnchorsDock::tr("line %1").arg(lineNumber)
                                             : AnchorsDock::tr("line %1 - %2").arg(lineNumber).arg(filename);
    const QString noteText = QString::fromStdString(entry.note);

    item->setIcon(COLUMN_ANCHOR, AnchorColorIcon(theme, entry.colorIndex, swatchPx));
    item->setText(COLUMN_ANCHOR, label);
    item->setData(COLUMN_ANCHOR, ANCHOR_KEY_LOCATOR_ROLE, QString::fromStdString(entry.pathKey));
    item->setData(COLUMN_ANCHOR, ANCHOR_KEY_LINE_ID_ROLE, QVariant::fromValue<qulonglong>(entry.lineId));

    // NoEditDelegate keeps the anchor column from being edited.
    item->setFlags(item->flags() | Qt::ItemIsEditable);

    // Say that it is rich text, because Qt guesses wrong for a note with an ampersand.
    const QString tooltipHtml = BuildAnchorTooltipHtml(entry.colorIndex, lineNumber, displayPath, noteText);
    item->setToolTip(COLUMN_ANCHOR, tooltipHtml);
    item->setToolTip(COLUMN_NOTE, tooltipHtml);
}

/** The place of a new anchor in a list that is sorted like AnchorManager::Entries. */
int SortedPosition(const QTreeWidget &tree, const AnchorManager::Key &key)
{
    // The locators are compared as UTF-8, because UTF-16 orders characters outside the basic plane differently.
    for (int row = 0; row < tree.topLevelItemCount(); ++row)
    {
        const QTreeWidgetItem *candidate = tree.topLevelItem(row);
        if (candidate == nullptr)
        {
            continue;
        }
        const std::string locator = candidate->data(COLUMN_ANCHOR, ANCHOR_KEY_LOCATOR_ROLE).toString().toStdString();
        const auto lineId = candidate->data(COLUMN_ANCHOR, ANCHOR_KEY_LINE_ID_ROLE).toULongLong();
        if (locator > key.locator || (locator == key.locator && lineId > static_cast<qulonglong>(key.lineId)))
        {
            return row;
        }
    }
    return tree.topLevelItemCount();
}

[[nodiscard]] AnchorKeyCarrier KeyOfItem(const QTreeWidgetItem &item)
{
    return AnchorKeyCarrier{
        .locator = item.data(COLUMN_ANCHOR, ANCHOR_KEY_LOCATOR_ROLE).toString(),
        .lineId = item.data(COLUMN_ANCHOR, ANCHOR_KEY_LINE_ID_ROLE).toULongLong(),
    };
}

/** What is current and selected in the list, by key, so that it survives filling the list again. */
struct TreeSelection
{
    std::optional<AnchorKeyCarrier> focused;
    /** The column too, so that a refresh does not move an edit of a note to the anchor. */
    int focusedColumn = COLUMN_ANCHOR;
    std::unordered_set<AnchorKeyCarrier, AnchorKeyCarrierHash> selected;
};

TreeSelection SelectionOf(const QTreeWidget &tree)
{
    TreeSelection selection;
    if (const QTreeWidgetItem *focused = tree.currentItem(); focused != nullptr)
    {
        selection.focused = KeyOfItem(*focused);
        if (tree.currentColumn() == COLUMN_NOTE)
        {
            selection.focusedColumn = COLUMN_NOTE;
        }
    }
    const auto items = tree.selectedItems();
    selection.selected.reserve(static_cast<std::size_t>(items.size()));
    for (const QTreeWidgetItem *item : items)
    {
        selection.selected.insert(KeyOfItem(*item));
    }
    return selection;
}

/** Selects in a filled list what was selected before. Anchors that are gone are left out. */
void Select(QTreeWidget &tree, const TreeSelection &selection, const std::optional<AnchorKeyCarrier> &remembered)
{
    if (!selection.focused.has_value() && selection.selected.empty() && !remembered.has_value())
    {
        return;
    }
    // One selectionChanged for all of it would be enough, and observers ask the list anyway.
    const QSignalBlocker blocker(&tree);
    for (int row = 0; row < tree.topLevelItemCount(); ++row)
    {
        QTreeWidgetItem *item = tree.topLevelItem(row);
        if (item == nullptr)
        {
            continue;
        }
        const AnchorKeyCarrier key = KeyOfItem(*item);
        if (selection.selected.contains(key))
        {
            item->setSelected(true);
        }
        if (selection.focused == key)
        {
            tree.setCurrentItem(item, selection.focusedColumn, QItemSelectionModel::NoUpdate);
        }
        if (remembered == key)
        {
            tree.setCurrentItem(item);
        }
    }
}

} // namespace

AnchorsDock::AnchorsDock(const ThemeControl &theme, QWidget *parent)
    : QDockWidget(tr("Anchors"), parent), mTheme(&theme)
{
    setObjectName(QStringLiteral("anchorsDock"));

    auto *host = new QWidget(this);
    auto *layout = new QVBoxLayout(host);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(4);

    auto *header = new QHBoxLayout();
    mClearAllButton = new QPushButton(tr("Clear All"), host);
    mClearAllButton->setObjectName(QStringLiteral("anchorsClearAll"));
    // Filling the list enables it once there is an anchor.
    mClearAllButton->setEnabled(false);
    header->addStretch(1);
    header->addWidget(mClearAllButton);
    layout->addLayout(header);

    mTree = new QTreeWidget(host);
    mTree->setObjectName(QStringLiteral("anchorsList"));
    mTree->setColumnCount(2);
    mTree->setHeaderLabels({tr("Anchor"), tr("Note")});
    mTree->setRootIsDecorated(false);
    mTree->setUniformRowHeights(true);
    mTree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    mTree->setContextMenuPolicy(Qt::CustomContextMenu);
    // A double click or F2 edits a note.
    mTree->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed);
    // The tree owns the delegate.
    mTree->setItemDelegateForColumn(COLUMN_ANCHOR, new NoEditDelegate(mTree));
    // Notes are the longer text, so their column takes the rest of the width.
    if (auto *headerView = mTree->header(); headerView != nullptr)
    {
        headerView->setSectionResizeMode(COLUMN_ANCHOR, QHeaderView::ResizeToContents);
        headerView->setSectionResizeMode(COLUMN_NOTE, QHeaderView::Stretch);
        headerView->setStretchLastSection(false);
    }
    layout->addWidget(mTree, 1);
    host->setFocusProxy(mTree);

    // The empty list says how to fill it.
    auto *const emptyLayout = new QVBoxLayout(mTree->viewport());
    auto *const emptyLabel = new QLabel(
        tr("Select a row and press %1 to %2 to anchor it.")
            .arg(
                QKeySequence(QStringLiteral("Ctrl+1")).toString(QKeySequence::NativeText),
                QKeySequence(QStringLiteral("Ctrl+8")).toString(QKeySequence::NativeText)
            ),
        mTree->viewport()
    );
    emptyLabel->setObjectName(QStringLiteral("anchorsEmptyLabel"));
    emptyLabel->setAlignment(Qt::AlignCenter);
    emptyLabel->setWordWrap(true);
    emptyLabel->setForegroundRole(QPalette::PlaceholderText);
    emptyLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
    emptyLayout->addWidget(emptyLabel);
    const auto showWhenEmpty = [this, emptyLabel] { emptyLabel->setVisible(mTree->topLevelItemCount() == 0); };
    for (const auto signal : {&QAbstractItemModel::rowsInserted, &QAbstractItemModel::rowsRemoved})
    {
        connect(mTree->model(), signal, emptyLabel, showWhenEmpty);
    }
    connect(mTree->model(), &QAbstractItemModel::modelReset, emptyLabel, showWhenEmpty);

    setWidget(host);

    // A double click and Enter go to the row. OnItemActivated leaves the note column to the editor.
    connect(mTree, &QTreeWidget::itemDoubleClicked, this, &AnchorsDock::OnItemActivated);
    connect(mTree, &QTreeWidget::itemActivated, this, &AnchorsDock::OnItemActivated);
    connect(mTree, &QTreeWidget::itemChanged, this, &AnchorsDock::OnItemChanged);
    connect(mTree, &QTreeWidget::currentItemChanged, this, &AnchorsDock::RememberCurrent);
    connect(mTree, &QWidget::customContextMenuRequested, this, &AnchorsDock::OnContextMenuRequested);
    OpenMenuWithKeys(mTree);
    connect(mClearAllButton, &QPushButton::clicked, this, &AnchorsDock::OnClearAllClicked);

    // F2 edits a note here, although it is a shortcut of the window too.
    mTree->installEventFilter(this);

    // The list is filled when the dock becomes visible, so the constructor does not fill it.
    connect(this, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        mPerceivedVisible = visible;
        if (visible)
        {
            RefreshAlways();
        }
    });
}

void AnchorsDock::InstallSessionSubscriptions()
{
    // A change of one anchor changes only its entry, so that an edit of another note goes on. The other changes fill
    // the list again.
    if (mAnchors != nullptr)
    {
        mSessionConnections += connect(mAnchors, &AnchorManager::anchorChanged, this, &AnchorsDock::OnAnchorChanged);
        mSessionConnections +=
            connect(mAnchors, &AnchorManager::anchorNoteChanged, this, &AnchorsDock::OnAnchorNoteChanged);
        mSessionConnections += connect(mAnchors, &AnchorManager::anchorsReset, this, [this]() { Refresh(); });
    }

    // A new batch of rows can change which file a line belongs to, and so the names in the list.
    if (mModel != nullptr)
    {
        mSessionConnections += connect(mModel, &QAbstractItemModel::modelReset, this, [this]() { Refresh(); });
    }

    // The colors of the squares come from the theme.
    mSessionConnections += connect(mTheme, &ThemeControl::themeChanged, this, [this] { Refresh(); });
}

void AnchorsDock::CloseInPlaceEditors()
{
    if (mTree == nullptr)
    {
        return;
    }
    // Takes the focus from an open editor, which closes it. Text that it writes back on the way is ignored, so it does
    // not reach the anchors of the session that is going away.
    ++mSuppressItemChanged;
    mTree->setCurrentItem(nullptr);
    mTree->clearFocus();
    --mSuppressItemChanged;
}

void AnchorsDock::Bind(const SessionBindContext &context)
{
    // Nothing to do for the same session with the same sources.
    LogSession *incoming = context.session.data();
    if (mBoundSession.data() == incoming && incoming != nullptr && mAnchors == context.anchors.data() &&
        mModel == context.model.data())
    {
        return;
    }

    // Disconnect before the sources are replaced.
    mSessionConnections.Clear();

    // Close an editor without writing to the anchors of the old session.
    CloseInPlaceEditors();

    // Clearing the items must not write their texts as notes.
    {
        ++mSuppressItemChanged;
        const auto suppressGuard = qScopeGuard([this] { --mSuppressItemChanged; });
        if (mTree != nullptr)
        {
            mTree->clear();
        }
    }

    mAnchors = context.anchors.data();
    mModel = context.model.data();

    mBoundSession = incoming;
    mView = context.view.data();

    InstallSessionSubscriptions();

    // Fills the list, unless the dock cannot be seen.
    Refresh();
}

void AnchorsDock::RememberCurrent(const QTreeWidgetItem *current)
{
    // The program also changes the current item while it fills the list. Only a choice of the user is kept.
    if (mSuppressItemChanged > 0 || mView.isNull())
    {
        return;
    }
    mView->UiState().anchor = current != nullptr ? std::optional(KeyOf(current)) : std::nullopt;
}

void AnchorsDock::Unbind()
{
    mSessionConnections.Clear();
    CloseInPlaceEditors();
    ++mSuppressItemChanged;
    if (mTree != nullptr)
    {
        mTree->clear();
    }
    --mSuppressItemChanged;
    mAnchors = nullptr;
    mModel = nullptr;
    // The theme belongs to the window and stays.
    mBoundSession = nullptr;
    mView = nullptr;
}

LogSession *AnchorsDock::BoundSession() const noexcept
{
    return mBoundSession.data();
}

void AnchorsDock::Refresh()
{
    // The list is filled when the dock becomes visible.
    if (!IsVisibleForRefresh())
    {
        return;
    }
    RefreshAlways();
}

void AnchorsDock::RefreshAlways()
{
    if (mTree == nullptr)
    {
        return;
    }
    const TreeSelection selection = SelectionOf(*mTree);

    // A list that was empty, after a tab switch or while hidden, gets the anchor that the view remembers.
    std::optional<AnchorKeyCarrier> remembered;
    const std::optional<AnchorManager::Key> anchor = mView.isNull() ? std::nullopt : mView->UiState().anchor;
    if (!selection.focused.has_value() && anchor.has_value())
    {
        remembered = AnchorKeyCarrier{.locator = QString::fromStdString(anchor->locator), .lineId = anchor->lineId};
    }

    // Filling the list changes items, which must not be written back as notes.
    ++mSuppressItemChanged;
    const auto suppressGuard = qScopeGuard([this] { --mSuppressItemChanged; });
    mTree->clear();
    if (mAnchors == nullptr)
    {
        return;
    }

    // Asked once for all squares.
    const int swatchPx = SwatchIconPixels(this);

    const auto entries = mAnchors->Entries();
    for (const auto &entry : entries)
    {
        auto *item = new QTreeWidgetItem(mTree);
        PopulateAnchorCellForEntry(item, entry, mModel.data(), mBoundSession.data(), *mTheme, swatchPx);
        // No editor is open on a list that was just cleared.
        item->setText(COLUMN_NOTE, QString::fromStdString(entry.note));
    }
    UpdateClearAllButton();
    Select(*mTree, selection, remembered);
}

bool AnchorsDock::IsVisibleForRefresh() const noexcept
{
    if (isHidden())
    {
        return false;
    }
    return mPerceivedVisible;
}

void AnchorsDock::closeEvent(QCloseEvent *event)
{
    QDockWidget::closeEvent(event);
    if (event->isAccepted())
    {
        emit closed();
    }
}

bool AnchorsDock::eventFilter(QObject *watched, QEvent *event)
{
    if (watched != mTree || (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress))
    {
        return QDockWidget::eventFilter(watched, event);
    }
    const auto *const keyEvent =
        static_cast<const QKeyEvent *>(event); // NOLINT(cppcoreguidelines-pro-type-static-cast-downcast)
    const bool editsNote = keyEvent->key() == Qt::Key_F2 && mTree->currentItem() != nullptr;
    // Keys that the note editor does not use come here too, and there Delete belongs to the text.
    const bool removes = keyEvent->key() == Qt::Key_Delete && mTree->hasFocus();
    if (keyEvent->modifiers() == Qt::NoModifier && (editsNote || removes))
    {
        // Accepting the override keeps the shortcuts of the window away, and the key itself comes next.
        event->accept();
        if (event->type() == QEvent::KeyPress && removes)
        {
            RemoveSelected();
        }
        else if (event->type() == QEvent::KeyPress && mTree->hasFocus())
        {
            BeginEditingCurrentNote();
        }
        return true;
    }
    return QDockWidget::eventFilter(watched, event);
}

int AnchorsDock::SourceRowForItem(const QTreeWidgetItem *item) const
{
    if (item == nullptr || mModel.isNull())
    {
        return -1;
    }
    const AnchorManager::Key key{
        .locator = item->data(COLUMN_ANCHOR, ANCHOR_KEY_LOCATOR_ROLE).toString().toStdString(),
        .lineId = item->data(COLUMN_ANCHOR, ANCHOR_KEY_LINE_ID_ROLE).toULongLong(),
    };
    return mModel->Anchors().RowOf(key);
}

void AnchorsDock::OnItemActivated(QTreeWidgetItem *item, int column)
{
    // Enter and a double click edit a note, so they only go to the row from the anchor column.
    if (column != COLUMN_ANCHOR)
    {
        return;
    }
    emit jumpToAnchorRequested(SourceRowForItem(item));
}

void AnchorsDock::OnItemChanged(QTreeWidgetItem *item, int column)
{
    if (mSuppressItemChanged > 0 || item == nullptr || mAnchors.isNull())
    {
        return;
    }
    // Only the note can be edited.
    if (column != COLUMN_NOTE)
    {
        return;
    }
    const AnchorManager::Key key{
        .locator = item->data(COLUMN_ANCHOR, ANCHOR_KEY_LOCATOR_ROLE).toString().toStdString(),
        .lineId = item->data(COLUMN_ANCHOR, ANCHOR_KEY_LINE_ID_ROLE).toULongLong(),
    };
    const QString sanitised = SanitiseNote(item->text(COLUMN_NOTE));
    if (sanitised != item->text(COLUMN_NOTE))
    {
        // Show the note as it is saved, without the line breaks and tabs that were typed or pasted.
        ++mSuppressItemChanged;
        const auto suppressGuard = qScopeGuard([this] { --mSuppressItemChanged; });
        item->setText(COLUMN_NOTE, sanitised);
    }
    // This can fill the list again, which deletes the item.
    mAnchors->SetAnchorNote(key, sanitised.toStdString());
}

void AnchorsDock::OnContextMenuRequested(const QPoint &pos)
{
    if (mTree == nullptr || mAnchors.isNull())
    {
        return;
    }
    const QTreeWidgetItem *item = mTree->itemAt(pos);
    if (item == nullptr)
    {
        return;
    }

    // The entries keep the keys of the anchors. The items can be gone when the user picks an entry, because a change of
    // the anchors fills the list again.
    const AnchorManager::Key key = KeyOf(item);
    std::vector<AnchorManager::Key> keys{key};
    for (const QTreeWidgetItem *const selected : mTree->selectedItems())
    {
        // Qt does not select an item because of a right click, so it can be missing here.
        if (selected != item)
        {
            keys.push_back(KeyOf(selected));
        }
    }
    const QString note = item->text(COLUMN_NOTE);

    auto *const menu = new QMenu(mTree);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(tr("Jump to Anchor"), this, [this, key] {
        if (!mModel.isNull())
        {
            emit jumpToAnchorRequested(mModel->Anchors().RowOf(key));
        }
    });
    menu->addAction(tr("Edit Note\u2026"), this, [this, key] { EditNoteOf(key); });
    const QList<QAction *> colors =
        AppendAnchorColors(menu->addMenu(tr("Set Color")), *mTheme, mAnchors->ColorFor(key));
    for (qsizetype color = 0; color < colors.size(); ++color)
    {
        connect(colors[color], &QAction::triggered, this, [this, keys, color] {
            if (!mAnchors.isNull())
            {
                mAnchors->SetAnchors(keys, static_cast<std::uint8_t>(color));
            }
        });
    }
    QAction *const copyNote =
        menu->addAction(tr("Copy Note"), this, [note] { QApplication::clipboard()->setText(note); });
    copyNote->setEnabled(!note.isEmpty());
    menu->addSeparator();
    menu->addAction(keys.size() > 1 ? tr("Remove %1 Anchors").arg(keys.size()) : tr("Remove"), this, [this, keys] {
        if (!mBoundSession.isNull())
        {
            mBoundSession->AnchorRemovals()->Remove(keys);
        }
    });
    menu->popup(mTree->viewport()->mapToGlobal(pos));
}

void AnchorsDock::EditNoteOf(const AnchorManager::Key &key)
{
    for (int row = 0; row < mTree->topLevelItemCount(); ++row)
    {
        if (QTreeWidgetItem *const item = mTree->topLevelItem(row); KeyOf(item) == key)
        {
            mTree->setCurrentItem(item, COLUMN_NOTE);
            mTree->editItem(item, COLUMN_NOTE);
            return;
        }
    }
}

void AnchorsDock::OnClearAllClicked()
{
    if (!mBoundSession.isNull())
    {
        mBoundSession->AnchorRemovals()->RemoveAll();
    }
}

void AnchorsDock::RemoveSelected()
{
    const QList<QTreeWidgetItem *> selected = mTree->selectedItems();
    if (selected.isEmpty() || mBoundSession.isNull())
    {
        return;
    }
    std::vector<AnchorManager::Key> keys;
    keys.reserve(static_cast<std::size_t>(selected.size()));
    int row = mTree->topLevelItemCount();
    for (QTreeWidgetItem *const item : selected)
    {
        keys.push_back(KeyOf(item));
        row = std::min(row, mTree->indexOfTopLevelItem(item));
    }
    mBoundSession->AnchorRemovals()->Remove(keys);

    // The next anchor moves up to the place of the removed ones. Selecting it lets the user go on from there.
    if (const int count = mTree->topLevelItemCount(); count > 0)
    {
        mTree->setCurrentItem(mTree->topLevelItem(std::min(row, count - 1)));
    }
}

void AnchorsDock::OnAnchorChanged(const AnchorManager::Key &key)
{
    // The list is filled when the dock becomes visible.
    if (!IsVisibleForRefresh() || mTree == nullptr || mAnchors.isNull())
    {
        return;
    }

    QTreeWidgetItem *const existing = ItemFor(key);
    const auto colourOpt = mAnchors->ColorFor(key);

    // A removed anchor takes only its entry with it, so an edit of another note goes on.
    if (!colourOpt.has_value())
    {
        if (existing != nullptr)
        {
            ++mSuppressItemChanged;
            const auto suppressGuard = qScopeGuard([this] { --mSuppressItemChanged; });
            const int idx = mTree->indexOfTopLevelItem(existing);
            if (idx >= 0)
            {
                delete mTree->takeTopLevelItem(idx);
            }
        }
        UpdateClearAllButton();
        return;
    }

    // The list leaves out anchors that are not saved, but Clear All removes them too.
    if (key.locator.empty())
    {
        UpdateClearAllButton();
        return;
    }

    // The note is not copied here. A new anchor has none, and a change of color keeps it.
    const loglib::AnchorEntry entry{
        .pathKey = key.locator,
        .lineId = key.lineId,
        .colorIndex = *colourOpt,
        .note = mAnchors->NoteFor(key).value_or(std::string{}),
    };

    // Changing the item must not write its text back as a note.
    ++mSuppressItemChanged;
    const auto suppressGuard = qScopeGuard([this] { --mSuppressItemChanged; });

    const int swatchPx = SwatchIconPixels(this);

    if (existing != nullptr)
    {
        PopulateAnchorCellForEntry(existing, entry, mModel.data(), mBoundSession.data(), *mTheme, swatchPx);
        UpdateClearAllButton();
        return;
    }

    auto *newItem = new QTreeWidgetItem();
    PopulateAnchorCellForEntry(newItem, entry, mModel.data(), mBoundSession.data(), *mTheme, swatchPx);
    // A new item has no open editor, so its note can be set.
    newItem->setText(COLUMN_NOTE, QString::fromStdString(entry.note));
    mTree->insertTopLevelItem(SortedPosition(*mTree, key), newItem);
    UpdateClearAllButton();
}

QTreeWidgetItem *AnchorsDock::ItemFor(const AnchorManager::Key &key) const
{
    // A linear search: the list has a few hundred rows at most, and a table beside it would have to stay in step.
    const QString locator = QString::fromStdString(key.locator);
    const auto lineId = static_cast<qulonglong>(key.lineId);
    for (int row = 0; row < mTree->topLevelItemCount(); ++row)
    {
        QTreeWidgetItem *candidate = mTree->topLevelItem(row);
        if (candidate != nullptr && candidate->data(COLUMN_ANCHOR, ANCHOR_KEY_LOCATOR_ROLE).toString() == locator &&
            candidate->data(COLUMN_ANCHOR, ANCHOR_KEY_LINE_ID_ROLE).toULongLong() == lineId)
        {
            return candidate;
        }
    }
    return nullptr;
}

void AnchorsDock::UpdateClearAllButton()
{
    if (mClearAllButton != nullptr)
    {
        mClearAllButton->setEnabled(!mAnchors->Empty());
    }
}

void AnchorsDock::OnAnchorNoteChanged(const AnchorManager::Key &key)
{
    // The list is filled when the dock becomes visible.
    if (!IsVisibleForRefresh() || mTree == nullptr || mAnchors.isNull())
    {
        return;
    }

    // A linear search, as in ItemFor.
    QTreeWidgetItem *target = nullptr;
    const QString keyLocator = QString::fromStdString(key.locator);
    const auto keyLineId = static_cast<qulonglong>(key.lineId);
    for (int row = 0; row < mTree->topLevelItemCount(); ++row)
    {
        QTreeWidgetItem *candidate = mTree->topLevelItem(row);
        if (candidate == nullptr)
        {
            continue;
        }
        if (candidate->data(COLUMN_ANCHOR, ANCHOR_KEY_LOCATOR_ROLE).toString() == keyLocator &&
            candidate->data(COLUMN_ANCHOR, ANCHOR_KEY_LINE_ID_ROLE).toULongLong() == keyLineId)
        {
            target = candidate;
            break;
        }
    }
    if (target == nullptr)
    {
        // The anchor is not in the list, for example because the dock was hidden when it was set.
        RefreshAlways();
        return;
    }

    const auto note = mAnchors->NoteFor(key);
    if (!note.has_value())
    {
        // The anchor is gone by now, so fill the list again without it.
        RefreshAlways();
        return;
    }
    const auto colorIndex = mAnchors->ColorFor(key).value_or(std::uint8_t{0});

    const QString noteText = QString::fromStdString(*note);
    const QString displayPath = DisplayPathForLocator(mBoundSession.data(), key.locator);
    const QString tooltipHtml =
        BuildAnchorTooltipHtml(colorIndex, LineNumberOf(mModel.data(), key.locator, key.lineId), displayPath, noteText);

    // Setting the text must not write it back as a note.
    ++mSuppressItemChanged;
    const auto suppressGuard = qScopeGuard([this] { --mSuppressItemChanged; });
    if (target->text(COLUMN_NOTE) != noteText)
    {
        target->setText(COLUMN_NOTE, noteText);
    }
    target->setToolTip(COLUMN_ANCHOR, tooltipHtml);
    target->setToolTip(COLUMN_NOTE, tooltipHtml);
}

void AnchorsDock::BeginEditingCurrentNote()
{
    if (mTree == nullptr)
    {
        return;
    }
    QTreeWidgetItem *item = mTree->currentItem();
    if (item == nullptr)
    {
        return;
    }
    // Some styles open an editor without giving it the keys if the tree has no focus, as after a click on Clear All.
    mTree->setFocus(Qt::ShortcutFocusReason);
    // The anchor column cannot be edited, so edit the note.
    mTree->setCurrentItem(item, COLUMN_NOTE);
    mTree->editItem(item, COLUMN_NOTE);
}

} // namespace logapp
