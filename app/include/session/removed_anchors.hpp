/**
 * @brief The anchors that the user removed from a session, so that they can be brought back.
 *
 * Removing anchors also removes their notes, and one click removes all of them. So everything that removes anchors for
 * the user goes through RemovedAnchors, which keeps a copy. Each session owns one. RowActions and AnchorsDock call it,
 * and StatusPanel offers to undo the last removal for a while.
 */
#pragma once

#include "models/anchor_manager.hpp"

#include <loglib/config/anchor_entry.hpp>

#include <QObject>
#include <QTimer>

#include <chrono>
#include <cstddef>
#include <span>
#include <vector>

namespace logapp
{

class LogModel;

/**
 * @brief Removes anchors and restores them.
 *
 * Several removals can be undone one after the other, beginning with the last one. The copies are dropped when the user
 * adds an anchor, because the user has then moved on.
 */
class RemovedAnchors : public QObject
{
    Q_OBJECT

public:
    /** @brief How long the offer to undo a removal is shown. Undo itself works for longer. */
    static constexpr std::chrono::milliseconds OFFER_TIMEOUT{30000};

    /** @brief The model says which rows still exist. Both must outlive this object. */
    RemovedAnchors(AnchorManager *anchors, const LogModel *model, QObject *parent);

    /** @brief Removes all anchors of the session. */
    void RemoveAll();

    /** @brief Removes the anchors of some rows. Rows without an anchor are skipped. */
    void Remove(std::span<const AnchorManager::Key> keys);

    /**
     * @brief Brings the anchors of the last removal back, with their colors and notes.
     *
     * An anchor stays away if a live tail has dropped its row in the meantime.
     */
    void Undo();

    /** @brief Drops all copies. Call it when the rows of the session are replaced. */
    void Forget();

    [[nodiscard]] bool CanUndo() const noexcept
    {
        return !mSteps.empty();
    }

    /** @brief How many anchors the last removal took away while undoing it is offered, and zero after that. */
    [[nodiscard]] std::size_t OfferedCount() const noexcept;

signals:
    /** @brief CanUndo or OfferedCount may have changed. */
    void changed();

private:
    /** @brief Removes anchors and keeps what is missing afterwards. */
    template <typename Removal> void Keep(Removal removal);

    /** @brief Drops the copies if an anchor was added. */
    void OnAnchorsChanged();

    AnchorManager *mAnchors;
    const LogModel *mModel;

    /** @brief The anchors of each removal, with the last removal at the end. */
    std::vector<std::vector<loglib::AnchorEntry>> mSteps;

    /** @brief Runs while the last removal is offered. */
    QTimer mOffer;

    /** @brief The number of anchors after the last change. */
    std::size_t mCount = 0;
    bool mChanging = false;
};

} // namespace logapp
