#include "session/removed_anchors.hpp"

#include "models/log_model.hpp"

#include <QScopedValueRollback>

#include <algorithm>
#include <iterator>
#include <utility>

namespace
{

AnchorManager::Key KeyOf(const loglib::AnchorEntry &entry)
{
    return {.locator = entry.pathKey, .lineId = entry.lineId};
}

} // namespace

RemovedAnchors::RemovedAnchors(AnchorManager *anchors, const LogModel *model, QObject *parent)
    : QObject(parent), mAnchors(anchors), mModel(model), mOffer(this), mCount(anchors->Count())
{
    mOffer.setSingleShot(true);
    mOffer.setInterval(OFFER_TIMEOUT);
    connect(&mOffer, &QTimer::timeout, this, &RemovedAnchors::changed);
    connect(anchors, &AnchorManager::anchorChanged, this, &RemovedAnchors::OnAnchorsChanged);
    connect(anchors, &AnchorManager::anchorsReset, this, &RemovedAnchors::OnAnchorsChanged);
}

void RemovedAnchors::RemoveAll()
{
    Keep([this] { mAnchors->ClearAll(); });
}

void RemovedAnchors::Remove(std::span<const AnchorManager::Key> keys)
{
    Keep([this, keys] { mAnchors->RemoveAnchors(keys); });
}

template <typename Removal> void RemovedAnchors::Keep(Removal removal)
{
    std::vector<loglib::AnchorEntry> removed = mAnchors->EntriesIncludingRuntimeOnly();
    {
        const QScopedValueRollback changing(mChanging, true);
        removal();
    }
    mCount = mAnchors->Count();
    std::erase_if(removed, [this](const loglib::AnchorEntry &entry) {
        return mAnchors->ColorFor(KeyOf(entry)).has_value();
    });
    if (removed.empty())
    {
        return;
    }
    mSteps.push_back(std::move(removed));
    mOffer.start();
    emit changed();
}

void RemovedAnchors::Undo()
{
    if (mSteps.empty())
    {
        return;
    }
    std::vector<loglib::AnchorEntry> restored = std::move(mSteps.back());
    mSteps.pop_back();
    mOffer.stop();

    // Only a stream loses rows, and only for its rows it is worth looking at the whole table.
    std::erase_if(restored, [this](const loglib::AnchorEntry &entry) {
        const RowAnchors &rows = mModel->Anchors();
        return (entry.pathKey.empty() || rows.IsStream(entry.pathKey)) && rows.RowOf(KeyOf(entry)) < 0;
    });
    std::ranges::move(mAnchors->EntriesIncludingRuntimeOnly(), std::back_inserter(restored));
    {
        const QScopedValueRollback changing(mChanging, true);
        // The colors come from anchors of this session, so none of them has to be changed.
        static_cast<void>(mAnchors->Replace(restored));
    }
    mCount = mAnchors->Count();
    emit changed();
}

void RemovedAnchors::Forget()
{
    if (mSteps.empty())
    {
        return;
    }
    mSteps.clear();
    mOffer.stop();
    emit changed();
}

std::size_t RemovedAnchors::OfferedCount() const noexcept
{
    return mOffer.isActive() && !mSteps.empty() ? mSteps.back().size() : 0;
}

void RemovedAnchors::OnAnchorsChanged()
{
    if (mChanging)
    {
        return;
    }
    const std::size_t before = std::exchange(mCount, mAnchors->Count());
    if (mCount > before)
    {
        Forget();
    }
}
