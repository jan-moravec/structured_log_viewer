#pragma once

#include "models/anchor_manager.hpp"
#include "support/scoped_connections.hpp"

#include <QDockWidget>
#include <QPersistentModelIndex>

#include <QPointer>
#include <optional>

class QCloseEvent;

namespace logapp
{

class AnchorManager;
class LogModel;
class LogSession;
class LogSessionView;
class RecordDetailsWidget;
class RememberedState;
struct SessionBindContext;

/**
 * @brief Dockable details view pinned to one source-model row.
 *
 * A `QPersistentModelIndex` follows surviving rows through insertions
 * and removals. Eviction invalidates the pin and displays a dedicated
 * placeholder. Expensive refreshes are skipped while the dock is not
 * perceptually visible.
 */
class RecordDetailsDock : public QDockWidget
{
    Q_OBJECT

public:
    /** @brief Creates a dock without a session. Bind gives it one. */
    explicit RecordDetailsDock(RememberedState &remembered, QWidget *parent = nullptr);

    /**
     * @brief Pins and displays a source row.
     * @param sourceRow Source-model row; invalid rows clear the view.
     */
    void ShowSourceRow(int sourceRow);

    /** @brief Clears the pin and shows the default placeholder. */
    void Clear();

    /**
     * @brief Returns the current pinned source row.
     * @return Source row, or -1 when no live row is pinned.
     */
    [[nodiscard]] int CurrentSourceRow() const noexcept;

    /**
     * @brief Returns the hosted detail widget.
     * @return A borrowed pointer owned by the dock.
     */
    [[nodiscard]] RecordDetailsWidget *Widget() const noexcept
    {
        return mWidget;
    }

    /**
     * @brief Binds the detail dock to a session context.
     * @param context Incoming session, model, and anchor sources.
     *
     * A changed binding invalidates the persistent index before
     * replacing its model, reconnects source subscriptions, and shows
     * the record that the view of the tab remembers. An identical
     * non-null binding is a no-op. An unbound context detaches sources
     * and shows the default placeholder. No ownership is transferred.
     */
    void Bind(const SessionBindContext &context);

    /** @brief Releases borrowed session sources. */
    void Unbind();

    /**
     * @brief Returns the currently bound session.
     * @return The borrowed session, or `nullptr` when unbound.
     */
    [[nodiscard]] LogSession *BoundSession() const noexcept;

    /**
     * @brief Reports whether model-driven refresh work should run.
     * @return True when the dock is perceptually visible.
     */
    [[nodiscard]] bool IsVisibleForRefresh() const noexcept;

signals:
    /**
     * @brief Requests opening the current record in another window.
     * @param sourceRow Current source row, or -1 when no row is pinned.
     */
    void openInNewWindowRequested(int sourceRow);

    /** @brief Emitted when the user closes the dock. */
    void closed();

protected:
    /**
     * @brief Emits `closed()` after an accepted close.
     * @param event Close event.
     */
    void closeEvent(QCloseEvent *event) override;

private:
    void RefreshFromModel();
    void OnOpenInNewWindowRequested();

    /** @brief Shows the evicted-record placeholder while retaining pin history. */
    void ShowEvictedPlaceholder();

    /** @brief Installs subscriptions for the current source aliases. */
    void InstallSourceSubscriptions();

    /** @brief Follows what changes the rows and columns of the shown record. */
    void SubscribeToModel();

    /** @brief Follows the anchor of the shown record and its note. */
    void SubscribeToAnchors();

    /** @brief Shows the record that a view remembers. Without a view, or without a record, shows the placeholder. */
    void ShowRecordOf(LogSessionView *view);

    /** @brief Writes which record the user chose into the view of the tab. */
    void Remember(std::optional<AnchorManager::Key> record);

    QPointer<LogModel> mModel;
    QPointer<AnchorManager> mAnchors;
    RecordDetailsWidget *mWidget = nullptr;
    // Persistent source-model pin; invalid when absent or evicted.
    QPersistentModelIndex mCurrentSourceIndex;
    // Distinguishes a never-pinned record from an evicted pin.
    bool mEverPinned = false;
    // Tracks whether updates should refresh the visible dock.
    bool mPerceivedVisible = true;

    // Subscriptions owned by the current source binding.
    ScopedConnections mSourceConnections;

    // The session that the sources belong to.
    QPointer<LogSession> mBoundSession;

    // The view that keeps the choices of the user for that session.
    QPointer<LogSessionView> mView;
};

} // namespace logapp
