/**
 * @brief The panel that lists the anchored rows of the selected tab and their notes.
 *
 * The anchors belong to the AnchorManager of the session. The dock shows them, lets the user edit their notes, change
 * or remove them, and asks to go to their rows. WindowDocks creates the dock and binds it to the selected tab.
 */
#pragma once

#include "models/anchor_manager.hpp"
#include "support/scoped_connections.hpp"

#include <QDockWidget>
#include <QPointer>

class QCloseEvent;
class QTreeWidget;
class QTreeWidgetItem;
class QPushButton;

namespace logapp
{

class LogModel;
class LogSession;
class LogSessionView;
class ThemeControl;
struct SessionBindContext;

/**
 * @brief Lists the anchors of a session and edits their notes.
 *
 * It follows changes of the anchors. While it cannot be seen it does not fill the list, and it catches up when it is
 * shown.
 */
class AnchorsDock : public QDockWidget
{
    Q_OBJECT

public:
    /** @brief Creates a dock without a session. Bind gives it one. */
    explicit AnchorsDock(const ThemeControl &theme, QWidget *parent = nullptr);

    /** @brief Fills the list again, unless the dock cannot be seen. */
    void Refresh();

    /**
     * @brief Shows the anchors of the session of a context.
     *
     * For another session, an open editor is closed without writing its text, and the list makes the anchor current
     * that the view of the tab remembers. Nothing happens for the session that is shown already. An unbound context
     * does what Unbind does. The dock owns nothing of the context.
     */
    void Bind(const SessionBindContext &context);

    /** @brief Empties the list and lets go of the session. */
    void Unbind();

    /** @brief Returns the session that is shown, or null. */
    [[nodiscard]] LogSession *BoundSession() const noexcept;

    /** @brief Whether the user can see the dock, so that changes are worth showing. */
    [[nodiscard]] bool IsVisibleForRefresh() const noexcept;

    /** @brief Opens the editor for the note of the current anchor, if there is one. */
    void BeginEditingCurrentNote();

    /** @brief Lets F2 edit the note of the current anchor, and Delete remove the selected anchors. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /**
     * @brief Emitted to go to the row of an anchor. The row is that of the model of the session, or -1 if it has no
     * row.
     */
    void jumpToAnchorRequested(int sourceRow);

    /** @brief Emitted when the user closes the dock. */
    void closed();

protected:
    /** @brief Emits closed if the close goes through. */
    void closeEvent(QCloseEvent *event) override;

private:
    /** @brief The row of the anchor of an item in the model of the session, or -1 if it has none. */
    [[nodiscard]] int SourceRowForItem(const QTreeWidgetItem *item) const;

    /** @brief Fills the list again, also while the dock cannot be seen. */
    void RefreshAlways();

    /** @brief The row of an anchor, or null. */
    [[nodiscard]] QTreeWidgetItem *ItemFor(const AnchorManager::Key &key) const;

    /** @brief Enables Clear All while there are anchors, shown in the list or not. */
    void UpdateClearAllButton();

    void OnItemActivated(QTreeWidgetItem *item, int column);
    void OnItemChanged(QTreeWidgetItem *item, int column);
    void OnContextMenuRequested(const QPoint &pos);
    void OnClearAllClicked();

    /** @brief Opens the editor in the list for the note of an anchor, if the list still has it. */
    void EditNoteOf(const AnchorManager::Key &key);

    /** @brief Writes which anchor the user made current into the view of the tab. */
    void RememberCurrent(const QTreeWidgetItem *current);

    /** @brief Removes the selected anchors and selects the next one. */
    void RemoveSelected();

    /** @brief Adds, recolors or removes the entry of one anchor. The other entries stay, so an open editor stays too.
     */
    void OnAnchorChanged(const AnchorManager::Key &key);

    /** @brief Shows the new note of one anchor in its entry and tooltip. */
    void OnAnchorNoteChanged(const AnchorManager::Key &key);

    QPointer<AnchorManager> mAnchors;
    QPointer<LogModel> mModel;
    QPointer<const ThemeControl> mTheme;

    QTreeWidget *mTree = nullptr;
    QPushButton *mClearAllButton = nullptr;

    // Whether the last change of visibility showed the dock. A dock behind another tab is not hidden, but cannot be
    // seen.
    bool mPerceivedVisible = false;

    // Above 0 while the dock changes items itself, so that those changes are not written back as notes.
    int mSuppressItemChanged = 0;

    // The connections to the session that is shown.
    ScopedConnections mSessionConnections;

    // The session that is shown, or null.
    QPointer<LogSession> mBoundSession;

    // The view that keeps the choices of the user for that session.
    QPointer<LogSessionView> mView;

    /** @brief Installs subscriptions for the current source aliases. */
    void InstallSessionSubscriptions();

    /** @brief Closes inline editors without committing into an outgoing session. */
    void CloseInPlaceEditors();
};

} // namespace logapp
