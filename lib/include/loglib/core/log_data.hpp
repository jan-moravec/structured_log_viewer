/**
 * @brief Container for parsed rows, their keys, their sources and the dictionaries of their enumeration cells.
 *
 * LogData owns the KeyIndex, the list of LineSources, the EnumDictionaryRegistry and the rows of one log. The key ids
 * in every row refer to the shared index, the text of a row comes from the source it came from, and an enumeration cell
 * turns into text through the registry, which every source points to. Parsers fill a LogData and LogTable consumes it.
 *
 * This is part of the core module.
 */
#pragma once

#include "loglib/core/enum_dictionary.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/key_index.hpp"
#include "loglib/core/line_source.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/core/stream_line_source.hpp"

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace loglib
{

namespace internal
{
struct LogDataTestAccess;
} // namespace internal

/**
 * @brief The rows, keys and sources of one log, loaded from one or more sources.
 *
 * It owns the canonical KeyIndex, and the key ids in every LogLine refer to it. It also owns the registry that turns
 * enumeration cells into text. The registry lives on the heap, so its address survives every move, and LogData points
 * each source at it when the source is added. The sources are FileLineSources for static files and StreamLineSources
 * for live streams. Sources lists them all and StreamSources the live ones; code that needs the source behind one row
 * asks the row.
 */
class LogData
{
public:
    LogData();

    /** @brief Builds a LogData from one source, its lines and the key index their key ids come from. */
    LogData(std::unique_ptr<LineSource> source, std::vector<LogLine> lines, KeyIndex keys);

    LogData(const LogData &) = delete;
    LogData &operator=(const LogData &) = delete;

    /**
     * @brief Moves the data. The sources and the registry stay at the same address, and rows resolve keys by id, so
     * they stay valid. A moved-from LogData has no registry and must be assigned before it is used again.
     */
    LogData(LogData &&other) noexcept = default;
    LogData &operator=(LogData &&other) noexcept = default;
    ~LogData() = default;

    /** @brief The sources in load order. The first one is the primary source. */
    [[nodiscard]] const std::vector<std::unique_ptr<LineSource>> &Sources() const noexcept;

    /** @brief The StreamLineSources among Sources, in load order. A loaded file has none, so a table is live exactly
     * when this is not empty. */
    [[nodiscard]] const std::vector<StreamLineSource *> &StreamSources() const noexcept;

    /** @brief Adds a source after the others, points it at the registry and returns it. The source stays at its
     * address. */
    LineSource &AddSource(std::unique_ptr<LineSource> source);

    /** @brief The dictionaries of the enumeration cells of every row. Enumeration inference fills it. */
    [[nodiscard]] EnumDictionaryRegistry &EnumDictionaries() noexcept
    {
        return *mEnumDictionaries;
    }
    [[nodiscard]] const EnumDictionaryRegistry &EnumDictionaries() const noexcept
    {
        return *mEnumDictionaries;
    }

    /** @brief The rows in order. A span stays valid until rows are appended or evicted. */
    [[nodiscard]] std::span<const LogLine> Lines() const noexcept
    {
        return std::span<const LogLine>(mLines).subspan(mHead);
    }

    [[nodiscard]] std::span<LogLine> Lines() noexcept
    {
        return std::span<LogLine>(mLines).subspan(mHead);
    }

    /**
     * @brief Drops the first count rows and frees their fields. The rows are not moved at once: LogData keeps a head
     * offset and moves the remaining rows only when the dropped ones are half of the storage, so a stream that evicts
     * after every batch does not move every row every time. The line sources are not told; the caller trims them.
     */
    void EvictPrefix(size_t count);

    /** @brief The key index that the key ids of all rows refer to. */
    const KeyIndex &Keys() const;
    KeyIndex &Keys();

    /**
     * @brief Appends a parsed batch of rows.
     *
     * For a file, lineOffsets extends the line offsets of the file source added last, the one being filled. A stream
     * source keeps its own line storage, so a streaming caller passes an empty vector. The multi-line spans are
     * registered after the offsets.
     */
    void AppendBatch(
        std::vector<LogLine> lines,
        const std::vector<uint64_t> &lineOffsets,
        std::span<const MultiLineRecordSpan> multiLineSpans = {}
    );

    /** @brief Reserves room for count line offsets in the file source being filled. Without one it does nothing. */
    void ReserveLineOffsets(size_t count);

private:
    friend struct internal::LogDataTestAccess;

    std::vector<std::unique_ptr<LineSource>> mSources;
    /** @brief The stream sources among mSources, so that locking and eviction do not have to ask each source for its
     * type. */
    std::vector<StreamLineSource *> mStreamSources;
    /** @brief The file source added last, which AppendBatch fills. Null until a file source is added. */
    FileLineSource *mFileBeingFilled = nullptr;
    /** @brief On the heap, so the sources' pointers to it survive a move of the LogData. */
    std::unique_ptr<EnumDictionaryRegistry> mEnumDictionaries;
    /** @brief Storage of the rows. The first mHead entries are evicted and hold no fields. */
    std::vector<LogLine> mLines;
    size_t mHead = 0;
    KeyIndex mKeys;
};

} // namespace loglib
