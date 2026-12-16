/**
 * @brief Line source for a live stream.
 *
 * A StreamLineSource keeps each line of a stream, and the strings that cannot be views, in memory. It can drop old
 * lines, which lets a live tail run for days with bounded memory. It only stores lines: the streaming parse reads the
 * bytes from a BytesProducer that the caller owns and appends the lines it cuts here. The parser must store owned
 * strings for it, because there is no stable file to point into.
 *
 * The line id of a row is a one-based number that AppendLine gives to each record, and it grows by one per record. A
 * record that spans several lines gets one id. An id counts the records appended so far, not physical lines, and
 * eviction does not renumber the records that remain. The header also holds the limits of the retention cap.
 *
 * This is part of the core module.
 */
#pragma once

#include "loglib/core/line_source.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <shared_mutex>
#include <string>
#include <string_view>

namespace loglib
{

/** @brief Default number of streamed lines kept before StreamLineSource::EvictBefore drops older lines. */
inline constexpr size_t DEFAULT_RETENTION_LINES = 10'000;

/** @brief Minimum number of streamed lines a retention cap may keep. */
inline constexpr size_t MIN_RETENTION_LINES = 1'000;

/** @brief Maximum number of streamed lines a retention cap may keep. */
inline constexpr size_t MAX_RETENTION_LINES = 1'000'000;

namespace internal
{
struct MemoryStats;
} // namespace internal

/**
 * @brief LineSource for a live stream, filled line by line by the streaming parse.
 *
 * It keeps the text of every line, and the decoded strings of that line, in memory. Eviction drops the entries of the
 * oldest lines, which is how a streaming session stays within its retention limit.
 *
 * - Its bytes are not stable, so parsers store decoded values as OwnedString cells. A Slice cell of a stream row is
 * a slice of the raw line of the row, which the source keeps.
 * - It supports eviction.
 * - A reader-writer lock guards all state, so a parser thread can append while other threads read or evict. A view from
 *   ResolveOwned or ResolveSlice is invalid once its line is evicted.
 * - Each read takes the lock on its own. A loop over many rows takes it once with a ReadBatch instead.
 */
class StreamLineSource final : public LineSource
{
public:
    /** @brief The display name is what a view shows for the source, usually a file path or an address. */
    explicit StreamLineSource(std::filesystem::path displayName);

    ~StreamLineSource() override;

    StreamLineSource(const StreamLineSource &) = delete;
    StreamLineSource &operator=(const StreamLineSource &) = delete;

    StreamLineSource(StreamLineSource &&) = delete;
    StreamLineSource &operator=(StreamLineSource &&) = delete;

    [[nodiscard]] const std::filesystem::path &Path() const noexcept override;
    [[nodiscard]] std::string RawLine(size_t lineId) const override;

    void AppendRawLine(size_t lineId, std::string &out) const override;

    [[nodiscard]] std::string_view ResolveSlice(
        uint64_t offset, uint32_t length, size_t lineId
    ) const noexcept override;

    [[nodiscard]] std::string_view ResolveOwned(
        uint64_t offset, uint32_t length, size_t lineId
    ) const noexcept override;

    [[nodiscard]] std::span<const char> StableBytes() const noexcept override;

    uint64_t AppendOwnedBytes(size_t lineId, std::string_view bytes) override;

    /** @brief Drops every line with an id below firstSurvivingLineId. No live row may still refer to those lines. */
    void EvictBefore(size_t firstSurvivingLineId);

    /** @brief The lowest line id that can still be resolved. */
    [[nodiscard]] size_t FirstAvailableLineId() const noexcept;

    /** @brief Adds a line with its decoded strings, which may be empty, and returns the new line id. */
    size_t AppendLine(std::string rawLine, std::string ownedBytes);

    /** @brief Number of lines held now, not counting evicted ones. */
    [[nodiscard]] size_t Size() const noexcept;

    /**
     * @brief Holds the read lock of a source on the calling thread, so the reads in between take no lock of their own.
     *
     * A filter or an exporter makes one for each chunk of rows, usually through LogTable::LockStreamsForReading.
     * Appends and evictions wait until it is destroyed, so keep it to one chunk. It does nothing for a null source, and
     * a second one for the same source on the same thread does nothing either. The thread must not append to or evict
     * from the source while it holds one.
     *
     * The per-row reads go through the LineSource interface, which cannot take a lock object as an argument without
     * slowing every read, so the batch tells them through a thread-local list that the lock is already held. A thread
     * can hold batches for several sources at once. Destroy them in the reverse order of their construction.
     */
    class ReadBatch
    {
    public:
        explicit ReadBatch(const StreamLineSource *source);
        ~ReadBatch();

        ReadBatch(const ReadBatch &) = delete;
        ReadBatch &operator=(const ReadBatch &) = delete;
        ReadBatch(ReadBatch &&) = delete;
        ReadBatch &operator=(ReadBatch &&) = delete;

    private:
        friend class StreamLineSource;

        /** @brief True when the calling thread holds a batch for source. */
        [[nodiscard]] static bool Holds(const StreamLineSource *source) noexcept;

        const StreamLineSource *mSource = nullptr;
        const ReadBatch *mPrevious = nullptr;
    };

private:
    friend struct internal::MemoryStats;

    /** @brief Heap bytes held by line text and decoded strings, counting capacity. For the memory benchmark. */
    [[nodiscard]] size_t OwnedMemoryBytes() const noexcept;

    [[nodiscard]] bool LineIsLiveLocked(size_t lineId) const noexcept;
    [[nodiscard]] size_t IndexForLocked(size_t lineId) const noexcept;

    std::filesystem::path mDisplayName;

    /** @brief A shared lock for a read, which holds nothing when the thread holds a ReadBatch for this source. */
    [[nodiscard]] std::shared_lock<std::shared_mutex> LockForRead() const;

    /** @brief Guards every member below. Readers share it, and appends and evictions take it alone. */
    mutable std::shared_mutex mLock;

    /** @brief Line text without its line ending. Appending to a deque does not move existing entries. */
    std::deque<std::string> mLines;

    /** @brief Decoded strings of each line, indexed like mLines. */
    std::deque<std::string> mLineOwnedBytes;

    size_t mFirstAvailableLineId = 1;
    size_t mNextLineId = 1;
};

} // namespace loglib
