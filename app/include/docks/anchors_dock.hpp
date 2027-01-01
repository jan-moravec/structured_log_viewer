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
 * @brief Dockable list of anchored rows and editable anchor notes.
 *
 * The dock borrows its session collaborators, tracks their signals,
 * and defers refresh work while hidden.
 */
class AnchorsDock : public QDockWidget
{
    Q_OBJECT

public:
    /** @brief Creates a dock without a session. Bind gives it one. */
    explicit AnchorsDock(const ThemeControl &theme, QWidget *parent = nullptr);

    /** @brief Refreshes the anchor list when the dock is visible. */
    void Refresh();

    /**
     * @brief Binds the dock to a session context.
     * @param context Borrowed session, model and anchor manager aliases.
     *
     * A changed binding closes editors, disconnects subscriptions,
     * clears the tree and installs the new aliases. The list then
     * makes the anchor current that the view of the tab remembers,
     * once it is filled. An identical non-null binding is a no-op.
     * An unbound context produces the same visible state as `Unbind()`.
     * No ownership is transferred.
     */
    void Bind(const SessionBindContext &context);

    /**
     * @brief Releases borrowed session sources and clears the tree.
     */
    void Unbind();

    /**
     * @brief Returns the currently bound session.
     * @return The borrowed session, or `nullptr` when unbound.
     */
    [[nodiscard]] LogSession *BoundSession() const noexcept;

    /**
     * @brief Reports whether signal-driven refresh work should run.
     * @return True when the dock is explicitly and perceptually visible.
     */
    [[nodiscard]] bool IsVisibleForRefresh() const noexcept;

    /** @brief Opens the current anchor's inline note editor, if any. */
    void BeginEditingCurrentNote();

    /** @brief Lets F2 edit the note of the current anchor, and Delete remove the selected anchors. */
    bool eventFilter(QObject *watched, QEvent *event) override;

signals:
    /**
     * @brief Requests navigation to an anchored source row.
     * @param sourceRow Source-model row, or -1 when the anchor has no live row.
     */
    void jumpToAnchorRequested(int sourceRow);

    /** @brief Emitted when the user closes the dock. */
    void closed();

protected:
    /**
     * @brief Handles dock closure and emits `closed()` when accepted.
     * @param event Close event.
     */
    void closeEvent(QCloseEvent *event) override;

private:
    /**
     * @brief Resolves an item's anchor key to a source row.
     * @param item Tree item to resolve.
     * @return Source-model row, or -1 when unavailable.
     */
    [[nodiscard]] int SourceRowForItem(const QTreeWidgetItem *item) const;

    /** @brief Rebuilds the tree without applying the visibility gate. */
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

    /**
     * @brief Updates one anchor entry without replacing its note editor.
     * @param key Anchor key that changed.
     */
    void OnAnchorChanged(const AnchorManager::Key &key);

    /**
     * @brief Updates one anchor note and its tooltip.
     * @param key Anchor key whose note changed.
     */
    void OnAnchorNoteChanged(const AnchorManager::Key &key);

    QPointer<AnchorManager> mAnchors;
    QPointer<LogModel> mModel;
    QPointer<const ThemeControl> mTheme;

    QTreeWidget *mTree = nullptr;
    QPushButton *mClearAllButton = nullptr;

    // Tracks visibility so hidden tabified docks skip refreshes.
    bool mPerceivedVisible = false;

    // Suppresses item-change feedback while refreshing tree text.
    int mSuppressItemChanged = 0;

    // Subscriptions owned by the current session binding.
    ScopedConnections mSessionConnections;

    // Currently bound session, or null while unbound.
    QPointer<LogSession> mBoundSession;

    // The view that keeps the choices of the user for that session.
    QPointer<LogSessionView> mView;

    /** @brief Installs subscriptions for the current source aliases. */
    void InstallSessionSubscriptions();

    /** @brief Closes inline editors without committing into an outgoing session. */
    void CloseInPlaceEditors();
};

} // namespace logapp
