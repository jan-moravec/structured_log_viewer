/**
 * @brief The panel with the fields of one record of the selected tab.
 *
 * The user picks the record in the table. The dock keeps showing it while rows are added and removed, and remembers it
 * for each tab in its view. WindowDocks creates the dock and binds it to the selected tab.
 */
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
 * @brief Shows one record of a session.
 *
 * It follows the record through changes of the log, and says so when the record is dropped from it. While the dock
 * cannot be seen it does not fill its fields again.
 */
class RecordDetailsDock : public QDockWidget
{
    Q_OBJECT

public:
    /** @brief Creates a dock without a session. Bind gives it one. */
    explicit RecordDetailsDock(RememberedState &remembered, QWidget *parent = nullptr);

    /** @brief Shows a row of the model of the session. A row that does not exist clears the dock. */
    void ShowSourceRow(int sourceRow);

    /** @brief Forgets the record and says that none is selected. */
    void Clear();

    /** @brief Returns the row that is shown, in the model of the session, or -1 if none is. */
    [[nodiscard]] int CurrentSourceRow() const noexcept;

    /** @brief Returns the widget with the fields, which the dock owns. */
    [[nodiscard]] RecordDetailsWidget *Widget() const noexcept
    {
        return mWidget;
    }

    /**
     * @brief Shows the record that the view of a tab remembers.
     *
     * Nothing happens for the session that is shown already. An unbound context empties the dock. The dock owns nothing
     * of the context.
     */
    void Bind(const SessionBindContext &context);

    /** @brief Empties the dock and lets go of the session. */
    void Unbind();

    /** @brief Returns the session that is shown, or null. */
    [[nodiscard]] LogSession *BoundSession() const noexcept;

    /** @brief Whether the user can see the dock, so that changes are worth showing. */
    [[nodiscard]] bool IsVisibleForRefresh() const noexcept;

signals:
    /** @brief Emitted to show the record in a window of its own. The row is -1 if none is shown. */
    void openInNewWindowRequested(int sourceRow);

    /** @brief Emitted when the user closes the dock. */
    void closed();

protected:
    /** @brief Emits closed if the close goes through. */
    void closeEvent(QCloseEvent *event) override;

private:
    void RefreshFromModel();
    void OnOpenInNewWindowRequested();

    /** @brief Says that the record is no longer in the log. */
    void ShowEvictedPlaceholder();

    /** @brief Connects to the model and the anchors of the session. */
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
    // The shown row in the model of the session. Invalid if no record is shown, or if it was removed.
    QPersistentModelIndex mCurrentSourceIndex;
    // Tells a record that was removed from the log apart from none having been chosen.
    bool mEverPinned = false;
    // Whether the last change of visibility showed the dock.
    bool mPerceivedVisible = true;

    // The connections to the session that is shown.
    ScopedConnections mSourceConnections;

    // The session that is shown, or null.
    QPointer<LogSession> mBoundSession;

    // The view that keeps the choices of the user for that session.
    QPointer<LogSessionView> mView;
};

} // namespace logapp
