#include "loglib/core/key_index.hpp"
#include "loglib/core/error.hpp"

#include "loglib/core/transparent_string_hash.hpp"

#include <tsl/robin_map.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <deque>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib
{
using loglib::TransparentStringEqual;
using loglib::TransparentStringHash;

struct KeyIndex::Impl
{
    /** The number of shards, a power of two, so the low bits of the hash pick the shard. */
    static constexpr size_t SHARD_COUNT = 16;
    static constexpr size_t SHARD_MASK = SHARD_COUNT - 1;

    struct Shard
    {
        tsl::robin_map<std::string, KeyId, TransparentStringHash, TransparentStringEqual> map;
        mutable std::shared_mutex mutex;
    };
    std::array<Shard, SHARD_COUNT> shards;

    /** The key text of each id. A deque does not move its strings when it grows, which KeyOf relies on. */
    std::deque<std::string> reverse;

    /** The number of ids handed out, kept apart so Size takes no lock. */
    std::atomic<size_t> size{0};

    /**
     * Guards the reverse list against KeyOf while a key is added. The strings do not move, but indexing
     * a deque reads its block map, which an append can reallocate.
     */
    mutable std::shared_mutex reverseMutex;

    static size_t ShardIndex(std::string_view key) noexcept
    {
        return std::hash<std::string_view>{}(key)&SHARD_MASK;
    }
};

KeyIndex::KeyIndex()
    : mImpl(std::make_unique<Impl>())
{
}

KeyIndex::~KeyIndex() = default;

KeyIndex::KeyIndex(KeyIndex &&) noexcept = default;
KeyIndex &KeyIndex::operator=(KeyIndex &&) noexcept = default;

KeyId KeyIndex::GetOrInsert(std::string_view key)
{
    Impl::Shard &shard = mImpl->shards[Impl::ShardIndex(key)];

    {
        const std::shared_lock<std::shared_mutex> lock(shard.mutex);
        if (auto it = shard.map.find(key); it != shard.map.end())
        {
            return it->second;
        }
    }

    const std::scoped_lock locks(shard.mutex, mImpl->reverseMutex);

    if (auto it = shard.map.find(key); it != shard.map.end())
    {
        return it->second;
    }

    // Append to the reverse list first, so the string address is stable before any other thread can see the new id. A
    // row stores a key id in 24 bits, so ids stop at MAX_ROW_KEY_ID.
    if (mImpl->reverse.size() > MAX_ROW_KEY_ID)
    {
        throw LimitError("A log can hold at most 16777216 distinct keys.");
    }
    const auto id = static_cast<KeyId>(mImpl->reverse.size());
    mImpl->reverse.emplace_back(key);
    shard.map.emplace(mImpl->reverse.back(), id);

    mImpl->size.store(mImpl->reverse.size(), std::memory_order_release);
    return id;
}

KeyId KeyIndex::Find(std::string_view key) const
{
    const Impl::Shard &shard = mImpl->shards[Impl::ShardIndex(key)];
    const std::shared_lock<std::shared_mutex> lock(shard.mutex);
    if (auto it = shard.map.find(key); it != shard.map.end())
    {
        return it->second;
    }
    return INVALID_KEY_ID;
}

std::string_view KeyIndex::KeyOf(KeyId id) const
{
    // The shared lock keeps the emplace_back of GetOrInsert from racing with operator[]. The returned view stays valid
    // after the lock is released, because deque element addresses are stable across inserts.
    const std::shared_lock<std::shared_mutex> lock(mImpl->reverseMutex);
    return mImpl->reverse[id];
}

size_t KeyIndex::Size() const noexcept
{
    return mImpl->size.load(std::memory_order_acquire);
}

size_t KeyIndex::EstimatedMemoryBytes() const
{
    // Sum the bucket array of each shard map and the strings of the reverse table. The per-entry overhead of the
    // robin_map is approximated as 1.5 times the key bytes, because exact accounting would need its implementation
    // details, and this is only a benchmark signal.
    size_t bytes = 0;
    for (const auto &shard : mImpl->shards)
    {
        const std::shared_lock<std::shared_mutex> lock(shard.mutex);
        bytes += shard.map.bucket_count() * (sizeof(std::string) + sizeof(KeyId));
        for (const auto &kv : shard.map)
        {
            if (kv.first.capacity() > sizeof(std::string))
            {
                bytes += kv.first.capacity();
            }
        }
    }
    {
        const std::shared_lock<std::shared_mutex> lock(mImpl->reverseMutex);
        // std::deque usually allocates fixed-size chunks, so approximate by the size of the string objects. The chunk
        // pointer map is negligible next to the strings for any realistic key count.
        bytes += mImpl->reverse.size() * sizeof(std::string);
        for (const auto &s : mImpl->reverse)
        {
            if (s.capacity() > sizeof(std::string))
            {
                bytes += s.capacity();
            }
        }
    }
    return bytes;
}

} // namespace loglib
