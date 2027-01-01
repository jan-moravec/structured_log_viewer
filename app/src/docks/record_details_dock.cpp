#include "docks/record_details_dock.hpp"

#include "docks/session_bind_context.hpp"
#include "models/anchor_manager.hpp"
#include "models/log_model.hpp"
#include "session/log_session.hpp"
#include "views/log_session_view.hpp"
#include "views/record_details_widget.hpp"

#include <QAbstractItemModel>
#include <QCloseEvent>
#include <QList>
#include <QModelIndex>
#include <QObject>

namespace logapp
{

RecordDetailsDock::RecordDetailsDock(RememberedState &remembered, QWidget *parent)
    : QDockWidget(tr("Record Details"), parent)
{
    setObjectName(QStringLiteral("recordDetailDock"));
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea | Qt::BottomDockWidgetArea);
    setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);

    mWidget = new RecordDetailsWidget(remembered, this);
    setWidget(mWidget);

    connect(
        mWidget, &RecordDetailsWidget::openInNewWindowRequested, this, &RecordDetailsDock::OnOpenInNewWindowRequested
    );

    // Track "is the user actually seeing this pane". `isHidden()`
    // alone misses tabified-dock cases where our tab is buried but
    // the explicit-hide flag is still false. On resume, refresh once
    // to catch up on changes we ignored while invisible.
    connect(this, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        const bool wasVisible = mPerceivedVisible;
        mPerceivedVisible = visible;
        if (visible && !wasVisible && mCurrentSourceIndex.isValid())
        {
            RefreshFromModel();
        }
    });

    Clear();
}

void RecordDetailsDock::InstallSourceSubscriptions()
{
    SubscribeToModel();
    SubscribeToAnchors();
}

void RecordDetailsDock::SubscribeToModel()
{
    if (mModel != nullptr)
    {
        // `modelReset` (file open, `LogModel::Reset`) drops every row
        // without firing `rowsRemoved`. Listening here keeps the dock
        // self-contained -- callers don't have to wire it.
        mSourceConnections += connect(mModel, &QAbstractItemModel::modelReset, this, &RecordDetailsDock::Clear);
        mSourceConnections +=
            connect(mModel, &QAbstractItemModel::rowsRemoved, this, [this](const QModelIndex &, int, int) {
                if (mCurrentSourceIndex.isValid())
                {
                    // Pinned row survives, only its index shifted; refresh
                    // so the summary's row number is current.
                    if (!IsVisibleForRefresh())
                    {
                        return;
                    }
                    RefreshFromModel();
                }
                else if (mEverPinned)
                {
                    // Pinned row was just evicted. Always swap to the
                    // dedicated placeholder (cheap; no field rebuild) so
                    // the next show surfaces "record is gone" instead of
                    // the default "select a row" prompt.
                    ShowEvictedPlaceholder();
                }
                // else: never pinned -- nothing to invalidate.
            });
        // Pinned-row edits (back-fill, header rename, enum promotion)
        // emit `dataChanged` covering the row. Without this the pane
        // would show stale values until the user re-selects the row.
        mSourceConnections += connect(
            mModel,
            &QAbstractItemModel::dataChanged,
            this,
            [this](const QModelIndex &topLeft, const QModelIndex &bottomRight, const QList<int> &roles) {
                if (!mCurrentSourceIndex.isValid())
                {
                    return;
                }
                if (!IsVisibleForRefresh())
                {
                    return;
                }
                // Skip style-only emits (theme-switch repaints): the
                // pane renders display-role text, so Background /
                // Foreground / Font flips don't change what we show.
                if (LogModel::IsStyleOnlyRoleChange(roles))
                {
                    return;
                }
                const int pinnedRow = mCurrentSourceIndex.row();
                if (pinnedRow >= topLeft.row() && pinnedRow <= bottomRight.row())
                {
                    RefreshFromModel();
                }
            }
        );
        // Column reorders (header drag, streaming `Time` bubble) and
        // new-key inserts change the order the Field/Value table
        // renders, so rebuild the field list. The pinned row itself
        // is unaffected -- column 0 is never removed.
        auto columnsLayoutChanged = [this]() {
            if (!IsVisibleForRefresh() || !mCurrentSourceIndex.isValid())
            {
                return;
            }
            RefreshFromModel();
        };
        mSourceConnections += connect(mModel, &QAbstractItemModel::columnsMoved, this, columnsLayoutChanged);
        mSourceConnections += connect(mModel, &QAbstractItemModel::columnsInserted, this, columnsLayoutChanged);
    }
}

void RecordDetailsDock::SubscribeToAnchors()
{
    // Subscribe directly to anchor signals so the pinned row's note
    // subline tracks edits from the Anchors dock / F4 shortcut. The
    // model's `dataChanged` emits pass `IsStyleOnlyRoleChange`, so
    // `RefreshFromModel` (raw-line read + JSON pretty-print + cell
    // rebuild) won't fire off them.
    if (mAnchors != nullptr)
    {
        // `anchorChanged`: add / remove flips subline visibility;
        // a pure recolour on an already-anchored row changes
        // nothing the widget renders, so skip the rebuild.
        mSourceConnections +=
            connect(mAnchors, &AnchorManager::anchorChanged, this, [this](const AnchorManager::Key &changedKey) {
                if (!IsVisibleForRefresh() || !mCurrentSourceIndex.isValid() || mModel.isNull())
                {
                    return;
                }
                const int pinnedRow = mCurrentSourceIndex.row();
                const auto pinnedKey = mModel->Anchors().KeyOf(pinnedRow);
                if (!pinnedKey.has_value() || *pinnedKey != changedKey)
                {
                    return;
                }
                const bool wasAnchored = mWidget->Content().anchorColorIndex.has_value();
                const bool nowAnchored = mModel->Anchors().ColorOf(pinnedRow).has_value();
                if (wasAnchored == nowAnchored)
                {
                    return;
                }
                RefreshFromModel();
            });
        // `anchorNoteChanged`: always changes visible text.
        mSourceConnections +=
            connect(mAnchors, &AnchorManager::anchorNoteChanged, this, [this](const AnchorManager::Key &changedKey) {
                if (!IsVisibleForRefresh() || !mCurrentSourceIndex.isValid() || mModel.isNull())
                {
                    return;
                }
                const int pinnedRow = mCurrentSourceIndex.row();
                const auto pinnedKey = mModel->Anchors().KeyOf(pinnedRow);
                if (pinnedKey.has_value() && *pinnedKey == changedKey)
                {
                    RefreshFromModel();
                }
            });
        // Bulk mutation: refresh unconditionally, the pinned row's
        // anchor state may have changed even if the key didn't.
        mSourceConnections += connect(mAnchors, &AnchorManager::anchorsReset, this, [this]() {
            if (!IsVisibleForRefresh() || !mCurrentSourceIndex.isValid())
            {
                return;
            }
            RefreshFromModel();
        });
    }
}

void RecordDetailsDock::Bind(const SessionBindContext &context)
{
    // The sources of a session stay the same objects, so a second bind to it keeps the persistent index.
    LogSession *incoming = context.session.data();
    if (!mBoundSession.isNull() && mBoundSession.data() == incoming)
    {
        return;
    }

    // Invalidate the persistent index and disconnect before replacing its model.
    mCurrentSourceIndex = QPersistentModelIndex();
    mEverPinned = false;

    mSourceConnections.Clear();

    mModel = context.model.data();
    mAnchors = context.anchors.data();

    InstallSourceSubscriptions();

    mBoundSession = incoming;

    ShowRecordOf(context.view.data());
}

void RecordDetailsDock::Unbind()
{
    Bind(SessionBindContext::MakeUnbound());
}

LogSession *RecordDetailsDock::BoundSession() const noexcept
{
    return mBoundSession.data();
}

void RecordDetailsDock::ShowRecordOf(LogSessionView *view)
{
    // Until the view is set below, nothing that is shown counts as a choice of the user.
    mView = nullptr;
    const std::optional<AnchorManager::Key> record = view != nullptr ? view->UiState().record : std::nullopt;
    const int row = record.has_value() && mModel != nullptr ? mModel->Anchors().RowOf(*record) : -1;
    if (row >= 0)
    {
        ShowSourceRow(row);
    }
    else
    {
        Clear();
        // The record that the user chose was dropped from the log since then.
        if (record.has_value())
        {
            mEverPinned = true;
            ShowEvictedPlaceholder();
        }
    }
    mView = view;
}

void RecordDetailsDock::Remember(std::optional<AnchorManager::Key> record)
{
    if (!mView.isNull())
    {
        mView->UiState().record = std::move(record);
    }
}

int RecordDetailsDock::CurrentSourceRow() const noexcept
{
    return mCurrentSourceIndex.isValid() ? mCurrentSourceIndex.row() : -1;
}

void RecordDetailsDock::ShowSourceRow(int sourceRow)
{
    if (!mModel)
    {
        Clear();
        return;
    }
    if (sourceRow < 0 || sourceRow >= mModel->rowCount())
    {
        Clear();
        return;
    }
    mCurrentSourceIndex = QPersistentModelIndex(mModel->index(sourceRow, 0));
    if (!mCurrentSourceIndex.isValid())
    {
        // Defensive: only happens if a future `LogModel` layout
        // produces zero columns with positive `rowCount`. Avoids
        // latching `mEverPinned` on a useless pin.
        Clear();
        return;
    }
    mEverPinned = true;
    Remember(mModel->Anchors().KeyOf(sourceRow));
    RefreshFromModel();
}

void RecordDetailsDock::Clear()
{
    mCurrentSourceIndex = QPersistentModelIndex();
    mEverPinned = false;
    RecordDetailsContent placeholder;
    placeholder.valid = false;
    placeholder.placeholderText = DefaultRecordDetailsPlaceholder();
    mWidget->SetContent(placeholder);
    Remember(std::nullopt);
}

void RecordDetailsDock::ShowEvictedPlaceholder()
{
    // Qt invalidated the persistent index during `rowsRemoved`;
    // reset it explicitly so `CurrentSourceRow()` is deterministic.
    mCurrentSourceIndex = QPersistentModelIndex();
    RecordDetailsContent placeholder;
    placeholder.valid = false;
    placeholder.placeholderText = EvictedRecordPlaceholder();
    mWidget->SetContent(placeholder);
}

void RecordDetailsDock::RefreshFromModel()
{
    if (!mModel || !mCurrentSourceIndex.isValid())
    {
        Clear();
        return;
    }
    mWidget->SetContent(BuildRecordDetailsContent(*mModel, mCurrentSourceIndex.row()));
}

bool RecordDetailsDock::IsVisibleForRefresh() const noexcept
{
    // `mPerceivedVisible` already tracks `visibilityChanged`, which
    // covers tabified docks (Qt fires `visibilityChanged(false)`
    // while `isHidden()` stays false) and lets headless tests drive
    // the gate by emitting the signal directly.
    return mPerceivedVisible;
}

void RecordDetailsDock::OnOpenInNewWindowRequested()
{
    // Read the row through the persistent index so eviction shifts
    // are reflected and the snapshot points at the actual record.
    emit openInNewWindowRequested(CurrentSourceRow());
}

void RecordDetailsDock::closeEvent(QCloseEvent *event)
{
    QDockWidget::closeEvent(event);
    if (event->isAccepted())
    {
        emit closed();
    }
}

} // namespace logapp
