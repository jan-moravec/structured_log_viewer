#include "loglib/output/session_bundle.hpp"
#include "loglib/config/session_bundle_format.hpp"

#include "loglib/core/error.hpp"
#include "loglib/core/internal/path_encoding.hpp"
#include "loglib/core/internal/temp_file.hpp"
#include "loglib/core/line_source.hpp"
#include "loglib/core/log_data.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/core/path_key.hpp"
#include "loglib/output/internal/normalized_json_row.hpp"
#include "loglib/output/internal/ordered_chunks.hpp"
#include "loglib/table/log_table.hpp"

#include <zstd.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace loglib
{
namespace
{

constexpr std::size_t MAX_RECORD_BYTES = 256U * 1024U * 1024U;
constexpr std::size_t MAX_METADATA_BYTES = 64U * 1024U * 1024U;
constexpr std::size_t PROGRESS_INTERVAL_ROWS = 4096;

/** The most compression threads that the writer starts when the caller leaves the number to the library. */
constexpr unsigned DEFAULT_WORKERS = 4;

void PollStop(const StopToken &token)
{
    if (token.StopRequested())
    {
        throw OperationCancelled{"Session bundle writing cancelled"};
    }
}

/**
 * How much text one compression thread takes at once. A stop has to wait for the threads to finish theirs. At high
 * levels zstd would choose up to 512 MiB, so one thread would do all the work and a stop would take as long as the rest
 * of the export.
 */
constexpr int JOB_BYTES = 1024 * 1024;

/**
 * How much of the text before its own a thread reads first, as a value of ZSTD_c_overlapLog. By default the high levels
 * read many times the size of a job, and zstd makes a job at least as large as this. These values stand for at most
 * JOB_BYTES. Zero is the default of zstd, which is small enough for the lower levels.
 */
int OverlapLogFor(int compressionLevel) noexcept
{
    constexpr int FIRST_HIGH_LEVEL = 16;
    // For the levels 16 to 22.
    constexpr std::array HIGH_LEVELS{6, 6, 6, 6, 4, 3, 2};
    if (compressionLevel < FIRST_HIGH_LEVEL)
    {
        return 0;
    }
    const auto index = static_cast<std::size_t>(compressionLevel - FIRST_HIGH_LEVEL);
    return HIGH_LEVELS[std::min(index, HIGH_LEVELS.size() - 1)];
}

class ZstdWriter
{
public:
    ZstdWriter(internal::TempFile &file, const SessionBundleWriteOptions &options)
        : mFile(file), mStopToken(options.stopToken), mContext(ZSTD_createCCtx()), mOutput(ZSTD_CStreamOutSize())
    {
        if (mContext == nullptr)
        {
            throw IoError("Session bundle: ZSTD_createCCtx failed");
        }
        SetParameter(ZSTD_c_compressionLevel, options.compressionLevel);
        SetParameter(ZSTD_c_checksumFlag, 1);
        // Asking for no workers lets the library choose, so that a bundle is compressed on several threads by default.
        // A negative number keeps the compression on the calling thread.
        const int workers =
            options.totalWorkers != 0
                ? options.totalWorkers
                : static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1U, DEFAULT_WORKERS));
        if (workers > 0)
        {
            SetParameter(ZSTD_c_nbWorkers, workers);
            SetParameter(ZSTD_c_jobSize, JOB_BYTES);
            SetParameter(ZSTD_c_overlapLog, OverlapLogFor(options.compressionLevel));
        }
    }

    ~ZstdWriter()
    {
        if (mContext != nullptr)
        {
            (void)ZSTD_freeCCtx(mContext);
        }
    }

    ZstdWriter(const ZstdWriter &) = delete;
    ZstdWriter &operator=(const ZstdWriter &) = delete;

    void Write(std::string_view bytes)
    {
        ZSTD_inBuffer input{.src = bytes.data(), .size = bytes.size(), .pos = 0};
        while (input.pos < input.size)
        {
            Drain(input, ZSTD_e_continue);
        }
    }

    void Finish()
    {
        ZSTD_inBuffer input{.src = nullptr, .size = 0, .pos = 0};
        std::size_t remaining = 1;
        while (remaining != 0)
        {
            remaining = Drain(input, ZSTD_e_end);
        }
    }

private:
    void SetParameter(ZSTD_cParameter parameter, int value)
    {
        const std::size_t result = ZSTD_CCtx_setParameter(mContext, parameter, value);
        if (ZSTD_isError(result))
        {
            throw IoError(std::string("Session bundle: zstd configuration failed: ") + ZSTD_getErrorName(result));
        }
    }

    std::size_t Drain(ZSTD_inBuffer &input, ZSTD_EndDirective directive)
    {
        // High levels take many seconds, most of them in Finish.
        PollStop(mStopToken);
        ZSTD_outBuffer output{.dst = mOutput.data(), .size = mOutput.size(), .pos = 0};
        const std::size_t result = ZSTD_compressStream2(mContext, &output, &input, directive);
        if (ZSTD_isError(result))
        {
            throw IoError(std::string("Session bundle: zstd compression failed: ") + ZSTD_getErrorName(result));
        }
        mFile.Write({mOutput.data(), output.pos});
        return result;
    }

    internal::TempFile &mFile;
    StopToken mStopToken;
    ZSTD_CCtx *mContext = nullptr;
    std::vector<char> mOutput;
};

/** The key of the anchor index below. It stores the path key by value so that the bytes outlive the insertion loop. */
struct AnchorLookupKey
{
    std::string pathKey;
    std::uint64_t lineId = 0;

    friend bool operator==(const AnchorLookupKey &, const AnchorLookupKey &) = default;
};

struct AnchorLookupKeyHash
{
    std::size_t operator()(const AnchorLookupKey &key) const noexcept
    {
        constexpr std::size_t GOLDEN_RATIO_HASH = 0x9E3779B9U;
        constexpr std::size_t LEFT_SHIFT = 6U;
        constexpr std::size_t RIGHT_SHIFT = 2U;
        const std::size_t pathKeyHash = std::hash<std::string>{}(key.pathKey);
        const std::size_t lineIdHash = std::hash<std::uint64_t>{}(key.lineId);
        return pathKeyHash ^
               (lineIdHash + GOLDEN_RATIO_HASH + (pathKeyHash << LEFT_SHIFT) + (pathKeyHash >> RIGHT_SHIFT));
    }
};

/**
 * One slot per anchor in the wanted set. found is false until the scan has matched a row. ambiguous means that the same
 * path key and line id matched more than once, so the anchor cannot resolve to a single dense row and is dropped.
 */
struct AnchorMatchSlot
{
    std::uint64_t row = 0;
    bool found = false;
    bool ambiguous = false;
};

/** The anchors to find, sized by the number of anchors and not by the number of rows. */
using AnchorWantedSet = std::unordered_map<AnchorLookupKey, AnchorMatchSlot, AnchorLookupKeyHash>;

AnchorWantedSet BuildAnchorWantedSet(const std::vector<AnchorEntry> &anchors)
{
    AnchorWantedSet wanted;
    wanted.reserve(anchors.size());
    for (const auto &anchor : anchors)
    {
        // Duplicate anchor keys share one lookup slot.
        wanted.try_emplace(AnchorLookupKey{.pathKey = anchor.pathKey, .lineId = anchor.lineId});
    }
    return wanted;
}

/**
 * The rows of a bundle: every line of the table, or the lines at a list of row numbers in the order given. Row numbers
 * in the bundle count the position in this view.
 */
class BundleRows
{
public:
    BundleRows(std::span<const LogLine> lines, std::span<const std::size_t> rows, bool all)
        : mLines(lines), mRows(rows), mAll(all)
    {
    }

    [[nodiscard]] std::size_t Size() const noexcept
    {
        return mAll ? mLines.size() : mRows.size();
    }

    [[nodiscard]] const LogLine &operator[](std::size_t position) const
    {
        if (mAll)
        {
            return mLines[position];
        }
        assert(mRows[position] < mLines.size() && "WriteSessionBundle: row number out of range");
        return mLines[mRows[position]];
    }

    [[nodiscard]] bool Empty() const noexcept
    {
        return Size() == 0;
    }

private:
    std::span<const LogLine> mLines;
    std::span<const std::size_t> mRows;
    bool mAll;
};

void PopulateAnchorMatches(AnchorWantedSet &wanted, const BundleRows &lines)
{
    if (wanted.empty())
    {
        return;
    }
    // Make the key of each source once.
    std::unordered_map<const LineSource *, std::string> pathKeyCache;

    for (std::size_t row = 0; row < lines.Size(); ++row)
    {
        const LogLine &line = lines[row];
        const auto *source = line.Source();
        // Rows without a source cannot resolve an anchor.
        if (source == nullptr)
        {
            continue;
        }
        auto cacheIt = pathKeyCache.find(source);
        if (cacheIt == pathKeyCache.end())
        {
            cacheIt = pathKeyCache.emplace(source, MakePathKey(source->Path())).first;
        }
        AnchorLookupKey key;
        key.lineId = static_cast<std::uint64_t>(line.LineId());
        key.pathKey = cacheIt->second;
        // An empty key cannot identify an anchor source.
        if (key.pathKey.empty())
        {
            continue;
        }
        auto it = wanted.find(key);
        if (it == wanted.end())
        {
            continue;
        }
        if (!it->second.found)
        {
            it->second.row = static_cast<std::uint64_t>(row);
            it->second.found = true;
        }
        else
        {
            // A duplicate of path key and line id is dropped, and no arbitrary row is picked.
            it->second.ambiguous = true;
        }
    }
}

void RemapAnchors(LogConfiguration &configuration, const BundleRows &lines, std::string_view bundlePathKey)
{
    if (configuration.view.anchors.empty())
    {
        return;
    }
    AnchorWantedSet wanted = BuildAnchorWantedSet(configuration.view.anchors);
    PopulateAnchorMatches(wanted, lines);

    std::vector<AnchorEntry> remapped;
    remapped.reserve(configuration.view.anchors.size());
    for (const auto &anchor : configuration.view.anchors)
    {
        const AnchorLookupKey lookup{.pathKey = anchor.pathKey, .lineId = anchor.lineId};
        const auto it = wanted.find(lookup);
        if (it == wanted.end() || !it->second.found || it->second.ambiguous)
        {
            continue;
        }
        auto copy = anchor;
        copy.pathKey.assign(bundlePathKey);
        copy.lineId = it->second.row;
        remapped.push_back(std::move(copy));
    }
    configuration.view.anchors = std::move(remapped);
}

/** The parse format that matches the normalized UTC timestamps of a bundle. */
constexpr std::string_view BUNDLE_TIME_PARSE_FORMAT = "%FT%T";

/**
 * Makes sure that Time columns can parse the normalized timestamps of a bundle. The format is prepended, so that the
 * fast ISO parser runs first.
 */
void NormalizeTimeColumnParseFormats(LogConfiguration &configuration)
{
    for (auto &column : configuration.columns)
    {
        if (column.type != ColumnType::Time)
        {
            continue;
        }
        const auto exists = std::ranges::any_of(column.parseFormats, [](const std::string &format) {
            return format == BUNDLE_TIME_PARSE_FORMAT;
        });
        if (!exists)
        {
            column.parseFormats.insert(column.parseFormats.begin(), std::string(BUNDLE_TIME_PARSE_FORMAT));
        }
    }
}

} // namespace

namespace
{

void WriteBundle(
    const LogTable &table,
    const LogConfiguration &configuration,
    const BundleRows &lines,
    const std::filesystem::path &destination,
    const SessionBundleWriteOptions &options
)
{
    PollStop(options.stopToken);
    assert(!destination.empty() && !destination.filename().empty() && "WriteSessionBundle requires a destination file");

    if (lines.Size() > SESSION_BUNDLE_MAX_ROWS)
    {
        throw LimitError(
            "Session bundle row count exceeds the " + std::to_string(SESSION_BUNDLE_MAX_ROWS) + "-row limit"
        );
    }

    LogConfiguration embedded = configuration;
    NormalizeTimeColumnParseFormats(embedded);

    // The bundle is the only file of the embedded source, so its anchors point at it by path key.
    const std::string bundlePath = internal::PathToUtf8(destination);
    const std::string bundlePathKey = MakePathKey(destination);
    RemapAnchors(embedded, lines, bundlePathKey);
    embedded.source = SourceDescriptor{
        .kind = SourceDescriptor::Kind::File,
        .format = {.format = LogFormat::Json},
        .locators = {{.path = bundlePath, .key = bundlePathKey}},
    };

    const std::string metadata =
        SerializeSessionBundleMetadata(static_cast<std::uint64_t>(lines.Size()), embedded) + "\n";
    if (metadata.size() > MAX_METADATA_BYTES)
    {
        throw LimitError("Session bundle metadata exceeds the 64 MiB limit");
    }

    // A unique sibling keeps concurrent exports from sharing a staging file. The destructor removes it unless it
    // replaced the destination.
    internal::TempFile file(destination);
    ZstdWriter writer(file, options);
    writer.Write(metadata);

    // Threads write the rows of a chunk as text, and the compressor gets the chunks in row order.
    const std::size_t rowCount = lines.Size();
    internal::WriteInOrderedChunks<internal::NormalizedJsonRowWriter>(
        rowCount,
        PROGRESS_INTERVAL_ROWS,
        [&table] { return internal::NormalizedJsonRowWriter(table); },
        [&options] { PollStop(options.stopToken); },
        [&lines](
            internal::NormalizedJsonRowWriter &rowWriter, std::size_t first, std::size_t count, std::string &text
        ) {
            for (std::size_t row = first; row < first + count; ++row)
            {
                const std::size_t rowStart = text.size();
                rowWriter.Append(lines[row], text);
                if (text.size() - rowStart > MAX_RECORD_BYTES)
                {
                    throw LimitError("Session bundle row exceeds the 256 MiB limit");
                }
                text.push_back('\n');
            }
        },
        [&writer, &options, rowCount](std::size_t first, std::size_t count, const std::string &text) {
            writer.Write(text);
            const std::size_t done = first + count;
            if (options.progress && (done % PROGRESS_INTERVAL_ROWS) == 0)
            {
                options.progress(done, rowCount);
            }
        }
    );

    PollStop(options.stopToken);
    writer.Finish();
    // Emit one terminal progress update, including for empty bundles.
    const bool loopEmittedFinalTick = !lines.Empty() && (lines.Size() % PROGRESS_INTERVAL_ROWS) == 0;
    if (options.progress && !loopEmittedFinalTick)
    {
        options.progress(lines.Size(), lines.Size());
    }
    file.ReplaceDestination(destination);
}

} // namespace

void WriteSessionBundle(
    const LogTable &table,
    const LogConfiguration &configuration,
    const std::filesystem::path &destination,
    const SessionBundleWriteOptions &options
)
{
    const BundleRows rows(table.Data().Lines(), {}, true);
    WriteBundle(table, configuration, rows, destination, options);
}

void WriteSessionBundle(
    const LogTable &table,
    const LogConfiguration &configuration,
    std::span<const std::size_t> rows,
    const std::filesystem::path &destination,
    const SessionBundleWriteOptions &options
)
{
    const BundleRows selected(table.Data().Lines(), rows, false);
    WriteBundle(table, configuration, selected, destination, options);
}

} // namespace loglib
