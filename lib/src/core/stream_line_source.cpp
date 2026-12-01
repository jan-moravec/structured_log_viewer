#include "loglib/core/stream_line_source.hpp"

#include <algorithm>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace loglib
{

StreamLineSource::StreamLineSource(std::filesystem::path displayName)
    : LineSource(false), mDisplayName(std::move(displayName))
{
}

StreamLineSource::~StreamLineSource() = default;

const std::filesystem::path &StreamLineSource::Path() const noexcept
{
    return mDisplayName;
}

std::string StreamLineSource::RawLine(size_t lineId) const
{
    const auto guard = LockForRead();
    if (!LineIsLiveLocked(lineId))
    {
        throw std::out_of_range("StreamLineSource::RawLine: lineId " + std::to_string(lineId) + " is not available");
    }
    return mLines[IndexForLocked(lineId)];
}

void StreamLineSource::AppendRawLine(size_t lineId, std::string &out) const
{
    const auto guard = LockForRead();
    if (!LineIsLiveLocked(lineId))
    {
        throw std::out_of_range("StreamLineSource::RawLine: lineId " + std::to_string(lineId) + " is not available");
    }
    out.append(mLines[IndexForLocked(lineId)]);
}

std::string_view StreamLineSource::ResolveSlice(uint64_t offset, uint32_t length, size_t lineId) const noexcept
{
    const auto guard = LockForRead();
    if (!LineIsLiveLocked(lineId))
    {
        return {};
    }
    const std::string &line = mLines[IndexForLocked(lineId)];
    if (offset > line.size() || offset + length > line.size())
    {
        return {};
    }
    // Deque entries keep their address until they are evicted, so the view outlives the lock. Callers must not keep it
    // past the next EvictBefore for this line.
    return {line.data() + offset, length};
}

std::string_view StreamLineSource::ResolveOwned(uint64_t offset, uint32_t length, size_t lineId) const noexcept
{
    const auto guard = LockForRead();
    if (!LineIsLiveLocked(lineId))
    {
        return {};
    }
    const std::string &arena = mLineOwnedBytes[IndexForLocked(lineId)];
    if (offset > arena.size() || offset + length > arena.size())
    {
        return {};
    }
    // Deque entries keep their address until they are evicted, so the view outlives the lock. Callers must not keep it
    // past the next EvictBefore for this line.
    return {arena.data() + offset, length};
}

std::span<const char> StreamLineSource::StableBytes() const noexcept
{
    // The producer reuses its buffers, so a parser cannot point into them. The streaming loop turns values into slices
    // of the stored raw line afterwards, which the source resolves itself.
    return {};
}

uint64_t StreamLineSource::AppendOwnedBytes(size_t lineId, std::string_view bytes)
{
    const std::unique_lock guard(mLock);
    if (!LineIsLiveLocked(lineId))
    {
        throw std::out_of_range(
            "StreamLineSource::AppendOwnedBytes: lineId " + std::to_string(lineId) + " is not available"
        );
    }
    std::string &arena = mLineOwnedBytes[IndexForLocked(lineId)];
    const uint64_t offset = arena.size();
    arena.append(bytes.data(), bytes.size());
    return offset;
}

void StreamLineSource::EvictBefore(size_t firstSurvivingLineId)
{
    const std::unique_lock guard(mLock);
    if (firstSurvivingLineId <= mFirstAvailableLineId)
    {
        return;
    }
    // A target past the next line id drops everything held, and AppendLine continues at the next line id.
    const size_t target = std::min(firstSurvivingLineId, mNextLineId);
    const size_t drop = target - mFirstAvailableLineId;
    for (size_t i = 0; i < drop; ++i)
    {
        mLines.pop_front();
        mLineOwnedBytes.pop_front();
    }
    mFirstAvailableLineId = target;
}

size_t StreamLineSource::FirstAvailableLineId() const noexcept
{
    const auto guard = LockForRead();
    return mFirstAvailableLineId;
}

size_t StreamLineSource::AppendLine(std::string rawLine, std::string ownedBytes)
{
    const std::unique_lock guard(mLock);
    const size_t lineId = mNextLineId++;
    mLines.push_back(std::move(rawLine));
    mLineOwnedBytes.push_back(std::move(ownedBytes));
    return lineId;
}

size_t StreamLineSource::Size() const noexcept
{
    const auto guard = LockForRead();
    return mLines.size();
}

size_t StreamLineSource::OwnedMemoryBytes() const noexcept
{
    const auto guard = LockForRead();
    // A lower bound: the string objects and the capacity of each string. The deque's own blocks, the slack of short
    // strings and the members of this object are not counted. To see whether a stream keeps growing, a lower bound is
    // more useful than an estimate that mixes allocator rounding with real growth.
    size_t total = (mLines.size() + mLineOwnedBytes.size()) * sizeof(std::string);
    for (const auto &line : mLines)
    {
        total += line.capacity();
    }
    for (const auto &arena : mLineOwnedBytes)
    {
        total += arena.capacity();
    }
    return total;
}

namespace
{

/**
 * @brief The innermost ReadBatch the calling thread holds, or null. Each batch links to the one made before it, so a
 * thread can hold the read locks of several sources at once.
 */
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
thread_local const StreamLineSource::ReadBatch *tInnermostReadBatch = nullptr;

} // namespace

bool StreamLineSource::ReadBatch::Holds(const StreamLineSource *source) noexcept
{
    for (const ReadBatch *batch = tInnermostReadBatch; batch != nullptr; batch = batch->mPrevious)
    {
        if (batch->mSource == source)
        {
            return true;
        }
    }
    return false;
}

StreamLineSource::ReadBatch::ReadBatch(const StreamLineSource *source)
{
    if (source == nullptr || Holds(source))
    {
        return;
    }
    source->mLock.lock_shared();
    mSource = source;
    mPrevious = std::exchange(tInnermostReadBatch, this);
}

StreamLineSource::ReadBatch::~ReadBatch()
{
    if (mSource == nullptr)
    {
        return;
    }
    tInnermostReadBatch = mPrevious;
    mSource->mLock.unlock_shared();
}

std::shared_lock<std::shared_mutex> StreamLineSource::LockForRead() const
{
    if (ReadBatch::Holds(this))
    {
        return {};
    }
    return std::shared_lock(mLock);
}

bool StreamLineSource::LineIsLiveLocked(size_t lineId) const noexcept
{
    return lineId >= mFirstAvailableLineId && lineId < mNextLineId;
}

size_t StreamLineSource::IndexForLocked(size_t lineId) const noexcept
{
    return lineId - mFirstAvailableLineId;
}

} // namespace loglib
