#include "loglib/parse/internal/format_parsers.hpp"

#include "loglib/parse/format_detection.hpp"

#include "loglib/core/compact_log_value.hpp"
#include "loglib/core/file_line_source.hpp"
#include "loglib/core/log_line.hpp"
#include "loglib/core/stream_line_source.hpp"
#include "loglib/parse/internal/classify_bare_scalar.hpp"
#include "loglib/parse/internal/csv_tokenize.hpp"
#include "loglib/parse/internal/line_decoder.hpp"
#include "loglib/parse/internal/probe_line_view.hpp"
#include "loglib/parse/internal/static_parser_pipeline.hpp"
#include "loglib/parse/internal/streaming_parse_loop.hpp"
#include "loglib/parse/parse_sink.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <expected>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace loglib
{

namespace
{

constexpr size_t INITIAL_FIELD_CAPACITY = 16;

/** The error that both a file and a stream report for a header line that cannot be read. */
constexpr std::string_view INVALID_HEADER_MESSAGE = "Invalid CSV header.";

using internal::CsvCell;
using internal::TokenizeCsvLine;

/** Removes a UTF-8 byte order mark from the start of the text. */
std::string_view StripBom(std::string_view sv) noexcept
{
    if (sv.starts_with(internal::UTF8_BYTE_ORDER_MARK))
    {
        sv.remove_prefix(internal::UTF8_BYTE_ORDER_MARK.size());
    }
    return sv;
}

/**
 * Renames duplicate column names. The first keeps its name, and the later ones get the suffix _2, _3 and so on,
 * skipping names another column already has. A row needs each key once.
 */
void DeduplicateColumnNames(std::vector<std::string> &names)
{
    std::unordered_set<std::string> seen;
    seen.reserve(names.size());
    for (auto &name : names)
    {
        if (seen.insert(name).second)
        {
            continue;
        }
        const std::string base = name;
        int suffix = 2;
        std::string candidate = fmt::format("{}_{}", base, suffix);
        while (!seen.insert(candidate).second)
        {
            ++suffix;
            candidate = fmt::format("{}_{}", base, suffix);
        }
        name = std::move(candidate);
    }
}

/**
 * Reads a header line into the key id of each column, in the order of the cells of the data rows. internKey turns a
 * column name into its key id, and duplicate names are renamed first. Returns false when the header is empty or a
 * quoted cell is not closed.
 */
template <class InternKey>
bool ParseHeaderLine(
    std::string_view headerLine, const InternKey &internKey, std::string &headerScratch, std::vector<KeyId> &columnKeys
)
{
    columnKeys.clear();

    if (headerLine.empty())
    {
        return false;
    }

    std::vector<std::string> cellNames;
    cellNames.reserve(INITIAL_FIELD_CAPACITY);

    const bool ok =
        TokenizeCsvLine(headerLine, headerScratch, [&](const CsvCell &cell) { cellNames.emplace_back(cell.value); });
    if (!ok)
    {
        return false;
    }
    if (cellNames.empty())
    {
        return false;
    }

    DeduplicateColumnNames(cellNames);

    columnKeys.reserve(cellNames.size());
    for (auto &name : cellNames)
    {
        columnKeys.push_back(internKey(std::string_view(name)));
    }
    return true;
}

/** The header of a CSV file: its keys, where its text starts after a byte order mark, and its line number. */
struct CsvFileHeader
{
    std::vector<KeyId> keys;
    uint64_t offset = 0;
    size_t lineNumber = 0;
};

/**
 * Reads the first line that is not blank as the header. Gives nullopt for a file with no such line, and the line number
 * of the header when it is not a valid one. The keys of a header that is not valid are not interned.
 */
std::expected<std::optional<CsvFileHeader>, size_t> ReadCsvFileHeader(std::string_view bytes, KeyIndex &keys)
{
    std::string scratch;
    size_t lineNumber = 0;
    for (size_t cursor = 0; cursor < bytes.size();)
    {
        const internal::ProbeLine probe = internal::NextProbeLine(bytes, cursor);
        // A byte order mark is valid only at the very start of the file.
        const std::string_view line = cursor == 0 ? StripBom(probe.line) : probe.line;
        cursor = probe.nextOffset;
        ++lineNumber;
        if (line.empty())
        {
            continue;
        }
        CsvFileHeader header{.offset = static_cast<uint64_t>(line.data() - bytes.data()), .lineNumber = lineNumber};
        const auto intern = [&keys](std::string_view name) { return keys.GetOrInsert(name); };
        if (!ParseHeaderLine(line, intern, scratch, header.keys))
        {
            return std::unexpected(lineNumber);
        }
        return header;
    }
    return std::nullopt;
}

/** Counts the cells of a line, or returns nothing when a quoted cell is not closed. Only IsValid uses it. */
std::optional<size_t> CountCsvCells(std::string_view line, std::string &scratch)
{
    size_t count = 0;
    const bool ok = TokenizeCsvLine(line, scratch, [&](const CsvCell &) { ++count; });
    if (!ok)
    {
        return std::nullopt;
    }
    return count;
}

/**
 * Reads one record into compact values, with the key ids taken from the header, so no key lookup runs per cell. An
 * empty cell gives no field, which reads the same as an empty value. outRaggedExtra reports cells past the last header
 * column, which the caller turns into an error.
 */
void ParseCsvLine(
    std::string_view line,
    std::span<const KeyId> columnKeys,
    const char *fileBegin,
    size_t fileSize,
    std::string &ownedArena,
    std::string &quotedScratch,
    std::vector<loglib::CompactLogValue> &out,
    bool &outUnterminated,
    size_t &outRaggedExtra
)
{
    out.clear();
    // Exact upper bound: extras land in outRaggedExtra, not out.
    out.reserve(columnKeys.size());
    outUnterminated = false;
    outRaggedExtra = 0;

    size_t columnIndex = 0;
    const bool ok = TokenizeCsvLine(line, quotedScratch, [&](const CsvCell &cell) {
        if (columnIndex >= columnKeys.size())
        {
            ++outRaggedExtra;
            ++columnIndex;
            return;
        }
        const KeyId keyId = columnKeys[columnIndex];
        ++columnIndex;

        if (cell.value.empty() && !cell.wasQuoted)
        {
            return;
        }

        loglib::CompactLogValue compact;
        if (cell.wasQuoted)
        {
            if (cell.fromScratch)
            {
                // Scratch bytes are reused per cell; copy into the arena.
                const uint64_t offset = ownedArena.size();
                ownedArena.append(cell.value.data(), cell.value.size());
                compact = loglib::CompactLogValue::MakeOwnedString(offset, static_cast<uint32_t>(cell.value.size()));
            }
            else
            {
                compact = internal::MakeStringCompact(cell.value, fileBegin, fileSize, ownedArena);
            }
        }
        else
        {
            compact = internal::ClassifyBareScalar(cell.value, fileBegin, fileSize, ownedArena);
        }

        // Source order, not KeyId order; caller resorts before LogLine ctor.
        out.push_back(compact.WithKey(keyId));
    });

    outUnterminated = !ok;
}

/**
 * Keeps IsValid from accepting other formats: a CSV header has at least two cells, and at least two of them are not
 * empty.
 */
bool HeaderLineLooksLikeCsv(std::string_view line, std::string &scratch)
{
    size_t cellCount = 0;
    size_t nonEmptyCells = 0;
    const bool ok = TokenizeCsvLine(line, scratch, [&](const CsvCell &cell) {
        ++cellCount;
        if (!cell.value.empty())
        {
            ++nonEmptyCells;
        }
    });
    if (!ok)
    {
        return false;
    }
    return cellCount >= 2 && nonEmptyCells >= 2;
}

/**
 * The CSV decoder. A stream decoder reads the header from the first line that is not blank and returns Skip for it, and
 * when that line is not a valid header it reports one error and skips every later line, as a file parse stops. A file
 * decoder is given the key ids of the header, which the parser read up front, and the position of the header in the
 * file, where it returns Skip. The later lines use the key ids of the header.
 */
class CsvLineDecoder
{
public:
    /** A UTF-8 byte order mark can start the header line. */
    static constexpr bool STRIP_BOM = true;

    /** A decoder for a stream, which reads the header from the first line it gets. */
    CsvLineDecoder() = default;

    /**
     * A decoder for a file whose header was read already. The keys must outlive the decoder. headerOffset is where the
     * header text starts in the file, if the file has one.
     */
    CsvLineDecoder(std::span<const KeyId> fileHeader, std::optional<uint64_t> headerOffset)
        : mState(HeaderState::Read), mFileHeader(fileHeader), mHeaderOffset(headerOffset), mFromFile(true)
    {
    }

    internal::LineDecodeResult Decode(
        std::string_view line,
        internal::LineContext &ctx,
        std::vector<loglib::CompactLogValue> &out,
        std::string &errorOut
    )
    {
        out.clear();

        if (mState == HeaderState::Pending)
        {
            const auto internKey = [&](std::string_view name) {
                return internal::InternKeyVia(name, ctx.keys, ctx.keyCache);
            };
            if (!ParseHeaderLine(line, internKey, mQuotedScratch, mStreamHeader))
            {
                mState = HeaderState::Failed;
                errorOut = INVALID_HEADER_MESSAGE;
                return internal::LineDecodeResult::Error;
            }
            mState = HeaderState::Read;
            return internal::LineDecodeResult::Skip;
        }
        if (mState == HeaderState::Failed)
        {
            return internal::LineDecodeResult::Skip;
        }
        if (mHeaderOffset.has_value() && !ctx.stableBytes.empty() &&
            std::cmp_equal(line.data() - ctx.stableBytes.data(), *mHeaderOffset))
        {
            return internal::LineDecodeResult::Skip;
        }

        const std::span<const KeyId> columnKeys = ColumnKeys();
        try
        {
            bool unterminated = false;
            size_t raggedExtra = 0;
            ParseCsvLine(
                line,
                columnKeys,
                ctx.stableBytes.data(),
                ctx.stableBytes.size(),
                ctx.ownedBytes,
                mQuotedScratch,
                out,
                unterminated,
                raggedExtra
            );
            if (unterminated)
            {
                errorOut = "Unterminated quoted value.";
                return internal::LineDecodeResult::Error;
            }
            if (raggedExtra != 0)
            {
                errorOut = fmt::format(
                    "Row has {} extra cell(s) beyond the {}-column header.", raggedExtra, columnKeys.size()
                );
                return internal::LineDecodeResult::Error;
            }
            // A row stores its fields by ascending key id, and the header order may differ.
            std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) { return a.Key() < b.Key(); });
            return internal::LineDecodeResult::Emit;
        }
        catch (const std::exception &e)
        {
            errorOut = std::string(e.what());
            return internal::LineDecodeResult::Error;
        }
    }

    /** The result is a variable for the drivers, which compare it with INVALID_KEY_ID at run time. */
    // NOLINTNEXTLINE(readability-convert-member-functions-to-static)
    [[nodiscard]] KeyId ContinuationTarget() const noexcept
    {
        return INVALID_KEY_ID;
    }

private:
    enum class HeaderState : uint8_t
    {
        Pending,
        Read,
        Failed,
    };

    /** A span into the decoder's own vector would dangle when the decoder moves, so the stream keys are picked here. */
    [[nodiscard]] std::span<const KeyId> ColumnKeys() const noexcept
    {
        return mFromFile ? mFileHeader : std::span<const KeyId>(mStreamHeader);
    }

    HeaderState mState = HeaderState::Pending;
    std::span<const KeyId> mFileHeader;
    std::vector<KeyId> mStreamHeader;
    std::optional<uint64_t> mHeaderOffset;
    bool mFromFile = false;
    std::string mQuotedScratch;
};

static_assert(internal::LineDecoder<CsvLineDecoder>, "CsvLineDecoder must satisfy the LineDecoder concept");

} // namespace

namespace internal
{

bool LooksLikeCsv(std::string_view sniffBuffer)
{
    // Callers cap sniffBuffer at PROBE_BYTES_BUDGET, so the cursor bounds are sufficient.
    std::string scratch;
    size_t cursor = 0;

    std::string_view firstView;
    std::string firstStripped;
    bool firstFound = false;
    while (cursor < sniffBuffer.size())
    {
        const internal::ProbeLine probe = internal::NextProbeLine(sniffBuffer, cursor);
        cursor = probe.nextOffset;
        if (probe.line.empty())
        {
            continue;
        }
        firstStripped = std::string(StripBom(probe.line));
        firstView = firstStripped;
        firstFound = true;
        break;
    }
    if (!firstFound)
    {
        return false;
    }

    if (!HeaderLineLooksLikeCsv(firstView, scratch))
    {
        return false;
    }

    const auto headerCellCount = CountCsvCells(firstView, scratch);
    if (!headerCellCount)
    {
        return false;
    }

    // Second non-blank line must have the same cell count.
    while (cursor < sniffBuffer.size())
    {
        const internal::ProbeLine probe = internal::NextProbeLine(sniffBuffer, cursor);
        cursor = probe.nextOffset;
        if (probe.line.empty())
        {
            continue;
        }
        const auto rowCellCount = CountCsvCells(probe.line, scratch);
        if (!rowCellCount)
        {
            return false;
        }
        return *rowCellCount == *headerCellCount;
    }

    return false;
}

} // namespace internal

void internal::ParseCsvStream(
    BytesProducer &producer,
    StreamLineSource &source,
    ParseSink &sink,
    const ParserOptions &options,
    std::string readAhead
)
{
    CsvLineDecoder decoder;
    internal::RunStreamingParseLoop(producer, source, decoder, sink, options, std::move(readAhead));
}

void internal::ParseCsvFile(FileLineSource &source, ParseSink &sink, const ParserOptions &options)
{
    const std::span<const char> bytes = source.StableBytes();
    const auto header = ReadCsvFileHeader({bytes.data(), bytes.size()}, sink.Keys());
    if (!header)
    {
        // A malformed header gets one error and no data pipeline, so it is not buried under one ragged-row error per
        // data line.
        internal::FinishWithError(
            sink,
            ParseError{
                .firstLine = header.error(),
                .lastLine = header.error(),
                .message = std::string(INVALID_HEADER_MESSAGE),
            },
            header.error()
        );
        return;
    }

    // A file with no header line has no keys and nothing to skip. The decoders point into found, which outlives them
    // because the pipeline joins its workers before it returns. The header columns are interned already, so the
    // pipeline announces them as declared keys, even for a column that is empty in every row.
    const CsvFileHeader found = header->value_or(CsvFileHeader{});
    internal::RunStaticParserPipeline<CsvLineDecoder>(
        source,
        sink,
        options,
        [&found] {
            return CsvLineDecoder(found.keys, found.lineNumber != 0 ? std::optional(found.offset) : std::nullopt);
        },
        found.keys
    );
}

} // namespace loglib
