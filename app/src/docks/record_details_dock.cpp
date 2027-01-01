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

    // isHidden does not see a dock behind another tab, so the visibility signal is followed. A dock that comes back
    // reads its record again.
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
        // A reset drops every row without rowsRemoved.
        mSourceConnections += connect(mModel, &QAbstractItemModel::modelReset, this, &RecordDetailsDock::Clear);
        mSourceConnections +=
            connect(mModel, &QAbstractItemModel::rowsRemoved, this, [this](const QModelIndex &, int, int) {
                if (mCurrentSourceIndex.isValid())
                {
                    // The record is still there but may have moved, and the widget shows its row number.
                    if (!IsVisibleForRefresh())
                    {
                        return;
                    }
                    RefreshFromModel();
                }
                else if (mEverPinned)
                {
                    // The shown record was removed. Saying so costs little, so it is done while the dock is hidden too.
                    ShowEvictedPlaceholder();
                }
            });
        // Back-filled and newly typed values arrive as dataChanged for the row.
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
                // A change of colors or fonts does not change what the widget shows.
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
        // Moved and new columns change the order of the fields.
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
    // The note under the fields follows the anchors. The model announces anchors only as a change of colors, which is
    // skipped above.
    if (mAnchors != nullptr)
    {
        // A change of color alone changes nothing that the widget shows.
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
        // A note is shown, so every change of it counts.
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
        // Many anchors changed at once, and the shown one may be among them.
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
        // A model without columns gives no index to keep.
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
    // The row is gone, so CurrentSourceRow returns -1.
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
    // Set by the visibility signal, which Qt also sends for a dock behind another tab, where isHidden stays false.
    return mPerceivedVisible;
}

void RecordDetailsDock::OnOpenInNewWindowRequested()
{
    // The persistent index gives the row where the record is now.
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
