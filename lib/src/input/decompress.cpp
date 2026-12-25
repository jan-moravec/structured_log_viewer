#include "loglib/input/internal/decompress.hpp"

#include "loglib/core/error.hpp"
#include "loglib/core/internal/path_encoding.hpp"

#include <fmt/format.h>

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <ios>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

// The codec headers are linked privately to loglib. Keep their types in this file and do not surface them from the
// public header.
#include <bzlib.h>
#include <lzma.h>
#include <zlib.h>
#include <zstd.h>

namespace loglib
{

namespace
{

/**
 * Codec buffer sizes. Large blocks keep the number of reads and writes small; the decoders poll for progress and
 * cancellation once per output block.
 */
constexpr std::size_t INPUT_BLOCK_SIZE = 1024 * 1024;
constexpr std::size_t OUTPUT_BLOCK_SIZE = 4 * 1024 * 1024;

/** Bytes read for the codec probe. It matches the widest supported magic, the 6 bytes of .xz. */
constexpr std::size_t MAGIC_MAX_BYTES = 6;

/** Extension-independent codec signatures. */
constexpr std::array<std::uint8_t, 2> GZIP_MAGIC = {0x1f, 0x8b};
constexpr std::array<std::uint8_t, 3> BZIP2_MAGIC = {'B', 'Z', 'h'};
constexpr std::array<std::uint8_t, 6> XZ_MAGIC = {0xfd, '7', 'z', 'X', 'Z', 0x00};
constexpr std::array<std::uint8_t, 4> ZSTD_MAGIC = {0x28, 0xb5, 0x2f, 0xfd};

/** Zstd skippable-frame magic range from RFC 8878 §3.1.2. */
constexpr std::uint8_t ZSTD_SKIPPABLE_MAGIC_BYTE0_MASK = 0xF0;
constexpr std::uint8_t ZSTD_SKIPPABLE_MAGIC_BYTE0_VALUE = 0x50;
constexpr std::uint8_t ZSTD_SKIPPABLE_MAGIC_BYTE1 = 0x2A;
constexpr std::uint8_t ZSTD_SKIPPABLE_MAGIC_BYTE2 = 0x4D;
constexpr std::uint8_t ZSTD_SKIPPABLE_MAGIC_BYTE3 = 0x18;

/** Return whether bytes start with a zstd skippable frame. */
[[nodiscard]] bool IsZstdSkippableMagic(std::span<const std::uint8_t> haystack) noexcept
{
    return haystack.size() >= 4 &&
           (haystack[0] & ZSTD_SKIPPABLE_MAGIC_BYTE0_MASK) == ZSTD_SKIPPABLE_MAGIC_BYTE0_VALUE &&
           haystack[1] == ZSTD_SKIPPABLE_MAGIC_BYTE1 && haystack[2] == ZSTD_SKIPPABLE_MAGIC_BYTE2 &&
           haystack[3] == ZSTD_SKIPPABLE_MAGIC_BYTE3;
}

[[nodiscard]] bool StartsWith(std::span<const std::uint8_t> haystack, std::span<const std::uint8_t> needle) noexcept
{
    if (haystack.size() < needle.size())
    {
        return false;
    }
    return std::memcmp(haystack.data(), needle.data(), needle.size()) == 0;
}

/** Reads up to max leading bytes. Throws if the file cannot be opened. */
[[nodiscard]] std::vector<std::uint8_t> ReadMagic(const std::filesystem::path &path, std::size_t max)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream.is_open())
    {
        throw IoError(fmt::format("Failed to open '{}' for codec sniff", internal::PathToUtf8(path)));
    }
    std::vector<std::uint8_t> out(max);
    stream.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(max));
    const auto got = static_cast<std::size_t>(stream.gcount());
    out.resize(got);
    return out;
}

/** ReadMagic without exceptions. Returns nothing on an I/O failure. */
[[nodiscard]] std::vector<std::uint8_t> TryReadMagic(const std::filesystem::path &path, std::size_t max) noexcept
{
    try
    {
        std::ifstream stream(path, std::ios::binary);
        if (!stream.is_open())
        {
            return {};
        }
        std::vector<std::uint8_t> out(max);
        stream.read(reinterpret_cast<char *>(out.data()), static_cast<std::streamsize>(max));
        const auto got = static_cast<std::size_t>(stream.gcount());
        out.resize(got);
        return out;
    }
    catch (...)
    {
        return {};
    }
}

[[nodiscard]] DecompressedFile::Codec DetectCodec(std::span<const std::uint8_t> magic) noexcept
{
    using Codec = DecompressedFile::Codec;
    if (StartsWith(magic, {GZIP_MAGIC.data(), GZIP_MAGIC.size()}))
    {
        return Codec::Gzip;
    }
    if (StartsWith(magic, {BZIP2_MAGIC.data(), BZIP2_MAGIC.size()}))
    {
        return Codec::Bzip2;
    }
    if (StartsWith(magic, {XZ_MAGIC.data(), XZ_MAGIC.size()}))
    {
        return Codec::Xz;
    }
    if (StartsWith(magic, {ZSTD_MAGIC.data(), ZSTD_MAGIC.size()}) || IsZstdSkippableMagic(magic))
    {
        return Codec::Zstd;
    }
    return Codec::None;
}

/** Counts the decompressed bytes, enforces the cap and passes them on. */
class Output
{
public:
    Output(
        const std::function<void(std::string_view)> &write,
        const std::filesystem::path &sourcePath,
        std::size_t maxDecompressedBytes
    )
        : mWrite(&write), mSourcePath(&sourcePath), mMaxBytes(maxDecompressedBytes)
    {
    }

    void Append(const void *data, std::size_t bytes)
    {
        if (bytes == 0)
        {
            return;
        }
        mSize += bytes;
        if (mMaxBytes != 0 && mSize > mMaxBytes)
        {
            throw LimitError(
                fmt::format(
                    "Decompressed output for '{}' exceeded the {}-byte cap "
                    "(would need at least {} bytes)",
                    internal::PathToUtf8(*mSourcePath),
                    mMaxBytes,
                    mSize
                )
            );
        }
        (*mWrite)(std::string_view(static_cast<const char *>(data), bytes));
    }

private:
    const std::function<void(std::string_view)> *mWrite;
    const std::filesystem::path *mSourcePath;
    std::size_t mMaxBytes;
    std::size_t mSize = 0;
};

/** Reports progress and polls the stop token. Every codec uses it. */
inline void ObservePoll(
    std::size_t bytesInSoFar,
    std::size_t totalBytesIn,
    const DecompressedFile::ProgressCallback &progress,
    const StopToken &stopToken
)
{
    if (progress)
    {
        progress({.bytesIn = bytesInSoFar, .totalBytesIn = totalBytesIn});
    }
    if (stopToken.StopRequested())
    {
        throw OperationCancelled("decompression cancelled by StopToken");
    }
}

// --- gzip / bzip2: concatenated-member streams -------------------------

/**
 * Decodes a stream made of one or more concatenated members. The codec adapter supplies the library calls: SetInput,
 * SetOutput, AvailIn, AvailOut, Step (returns true when a member ended, throws on error) and ResetForNextMember. A
 * stream that ends without a clean member end is truncated.
 */
template <typename Codec>
void DecodeConcatenatedMembers(
    Codec &codec,
    std::ifstream &in,
    Output &out,
    const std::filesystem::path &sourcePath,
    std::size_t totalBytesIn,
    const DecompressedFile::ProgressCallback &progress,
    const StopToken &stopToken
)
{
    std::vector<char> inBuf(INPUT_BLOCK_SIZE);
    std::vector<char> outBuf(OUTPUT_BLOCK_SIZE);

    std::size_t consumed = 0;
    // Preserve end-of-member state across chunk boundaries.
    bool memberEnded = false;
    for (;;)
    {
        in.read(inBuf.data(), static_cast<std::streamsize>(inBuf.size()));
        const auto gotSigned = in.gcount();
        if (gotSigned < 0)
        {
            throw IoError(fmt::format("Failed to read from '{}'", internal::PathToUtf8(sourcePath)));
        }
        const bool eof = in.eof() || gotSigned == 0;
        codec.SetInput(inBuf.data(), static_cast<std::size_t>(gotSigned));
        consumed += static_cast<std::size_t>(gotSigned);
        ObservePoll(consumed, totalBytesIn, progress, stopToken);

        // Pure-EOF read has nothing to decode; the check after the loop catches truncation.
        if (gotSigned == 0)
        {
            break;
        }

        // Drain all input and output, polling between decoder calls.
        while (true)
        {
            if (memberEnded)
            {
                if (codec.AvailIn() == 0)
                {
                    // Member ended at the chunk edge; wait for the next read to see if another follows.
                    break;
                }
                codec.ResetForNextMember(sourcePath, consumed);
            }
            ObservePoll(consumed, totalBytesIn, progress, stopToken);
            codec.SetOutput(outBuf.data(), outBuf.size());
            memberEnded = codec.Step(sourcePath, consumed);
            const std::size_t produced = outBuf.size() - codec.AvailOut();
            out.Append(outBuf.data(), produced);
            if (codec.AvailOut() != 0 && codec.AvailIn() == 0)
            {
                break;
            }
        }

        if (eof)
        {
            break;
        }
    }

    // Real EOF without a clean member end == truncation.
    if (!memberEnded)
    {
        throw FormatError(
            fmt::format(
                "Unexpected EOF in {} stream '{}' at input byte {}",
                Codec::NAME,
                internal::PathToUtf8(sourcePath),
                consumed
            )
        );
    }
}

class ZlibCodec
{
public:
    static constexpr std::string_view NAME = "gzip";

    explicit ZlibCodec(const std::filesystem::path &sourcePath)
    {
        // windowBits = 15 + 32: accept both zlib (RFC 1950) and gzip (RFC 1952), auto-detect across
        // concatenated members.
        if (::inflateInit2(&mStream, 15 + 32) != Z_OK)
        {
            throw IoError(fmt::format("Failed to init zlib inflate for '{}'", internal::PathToUtf8(sourcePath)));
        }
    }
    ~ZlibCodec() noexcept
    {
        (void)::inflateEnd(&mStream);
    }
    ZlibCodec(const ZlibCodec &) = delete;
    ZlibCodec &operator=(const ZlibCodec &) = delete;
    ZlibCodec(ZlibCodec &&) = delete;
    ZlibCodec &operator=(ZlibCodec &&) = delete;

    void SetInput(char *data, std::size_t size) noexcept
    {
        mStream.next_in = reinterpret_cast<Bytef *>(data);
        mStream.avail_in = static_cast<uInt>(size);
    }
    void SetOutput(char *data, std::size_t size) noexcept
    {
        mStream.next_out = reinterpret_cast<Bytef *>(data);
        mStream.avail_out = static_cast<uInt>(size);
    }
    [[nodiscard]] std::size_t AvailIn() const noexcept
    {
        return mStream.avail_in;
    }
    [[nodiscard]] std::size_t AvailOut() const noexcept
    {
        return mStream.avail_out;
    }

    void ResetForNextMember(const std::filesystem::path &sourcePath, std::size_t consumed)
    {
        if (::inflateReset(&mStream) != Z_OK)
        {
            throw FormatError(
                fmt::format(
                    "zlib inflateReset failed on '{}' at input byte {}", internal::PathToUtf8(sourcePath), consumed
                )
            );
        }
    }

    // Z_NO_FLUSH handles concatenated members uniformly; Z_FINISH + reset-on-Z_STREAM_END breaks when member
    // boundaries land mid-buffer.
    bool Step(const std::filesystem::path &sourcePath, std::size_t consumed)
    {
        const int ret = ::inflate(&mStream, Z_NO_FLUSH);
        switch (ret)
        {
        case Z_NEED_DICT:
        case Z_DATA_ERROR:
        case Z_MEM_ERROR:
        case Z_STREAM_ERROR:
            throw FormatError(
                fmt::format(
                    "zlib inflate error on '{}' at input byte {} (code {})",
                    internal::PathToUtf8(sourcePath),
                    consumed,
                    ret
                )
            );
        default:
            break;
        }
        return ret == Z_STREAM_END;
    }

private:
    z_stream mStream{};
};

class Bzip2Codec
{
public:
    static constexpr std::string_view NAME = "bzip2";

    explicit Bzip2Codec(const std::filesystem::path &sourcePath)
    {
        if (::BZ2_bzDecompressInit(&mStream, 0, 0) != BZ_OK)
        {
            throw IoError(fmt::format("Failed to init bzip2 for '{}'", internal::PathToUtf8(sourcePath)));
        }
    }
    ~Bzip2Codec() noexcept
    {
        (void)::BZ2_bzDecompressEnd(&mStream);
    }
    Bzip2Codec(const Bzip2Codec &) = delete;
    Bzip2Codec &operator=(const Bzip2Codec &) = delete;
    Bzip2Codec(Bzip2Codec &&) = delete;
    Bzip2Codec &operator=(Bzip2Codec &&) = delete;

    void SetInput(char *data, std::size_t size) noexcept
    {
        mStream.next_in = data;
        mStream.avail_in = static_cast<unsigned>(size);
    }
    void SetOutput(char *data, std::size_t size) noexcept
    {
        mStream.next_out = data;
        mStream.avail_out = static_cast<unsigned>(size);
    }
    [[nodiscard]] std::size_t AvailIn() const noexcept
    {
        return mStream.avail_in;
    }
    [[nodiscard]] std::size_t AvailOut() const noexcept
    {
        return mStream.avail_out;
    }

    // Reinitializes the decoder for the next concatenated member and keeps the input that is still pending.
    void ResetForNextMember(const std::filesystem::path &sourcePath, std::size_t consumed)
    {
        char *pendingIn = mStream.next_in;
        const unsigned pendingAvail = mStream.avail_in;
        if (::BZ2_bzDecompressEnd(&mStream) != BZ_OK || ::BZ2_bzDecompressInit(&mStream, 0, 0) != BZ_OK)
        {
            throw FormatError(
                fmt::format("bzip2 reset failed on '{}' at input byte {}", internal::PathToUtf8(sourcePath), consumed)
            );
        }
        mStream.next_in = pendingIn;
        mStream.avail_in = pendingAvail;
    }

    bool Step(const std::filesystem::path &sourcePath, std::size_t consumed)
    {
        const int ret = ::BZ2_bzDecompress(&mStream);
        if (ret != BZ_OK && ret != BZ_STREAM_END)
        {
            throw FormatError(
                fmt::format(
                    "bzip2 decompress error on '{}' at input byte {} (code {})",
                    internal::PathToUtf8(sourcePath),
                    consumed,
                    ret
                )
            );
        }
        return ret == BZ_STREAM_END;
    }

private:
    bz_stream mStream{};
};

void DecodeGzip(
    std::ifstream &in,
    Output &out,
    const std::filesystem::path &sourcePath,
    std::size_t totalBytesIn,
    const DecompressedFile::ProgressCallback &progress,
    const StopToken &stopToken
)
{
    ZlibCodec codec(sourcePath);
    DecodeConcatenatedMembers(codec, in, out, sourcePath, totalBytesIn, progress, stopToken);
}

void DecodeBzip2(
    std::ifstream &in,
    Output &out,
    const std::filesystem::path &sourcePath,
    std::size_t totalBytesIn,
    const DecompressedFile::ProgressCallback &progress,
    const StopToken &stopToken
)
{
    Bzip2Codec codec(sourcePath);
    DecodeConcatenatedMembers(codec, in, out, sourcePath, totalBytesIn, progress, stopToken);
}

// --- xz / lzma ---------------------------------------------------------

/** Decodes xz with the multi-threaded decoder of liblzma, which uses one worker for a stream of a single block. */
void DecodeXz(
    std::ifstream &in,
    Output &out,
    const std::filesystem::path &sourcePath,
    std::size_t totalBytesIn,
    const DecompressedFile::ProgressCallback &progress,
    const StopToken &stopToken
)
{
    lzma_stream strm = LZMA_STREAM_INIT;

    // Unknown CPU count falls back to one worker.
    std::uint32_t threads = ::lzma_cputhreads();
    if (threads == 0)
    {
        threads = 1;
    }

    lzma_mt mt = {};
    // Stream through concatenated members like the ST decoder does.
    mt.flags = LZMA_CONCATENATED;
    mt.threads = threads;
    // Bound cancellation latency while liblzma is idle.
    constexpr std::uint32_t XZ_MT_POLL_WINDOW_MS = 100;
    mt.timeout = XZ_MT_POLL_WINDOW_MS;
    // A hard cap that never fails with LZMA_MEMLIMIT_ERROR, because any file the single-threaded decoder accepts must
    // still open here.
    mt.memlimit_stop = UINT64_MAX;
    // Limit threading memory to 25% of RAM, or 512 MiB if unknown.
    constexpr std::uint64_t XZ_MEMLIMIT_FALLBACK_MIB = 512;
    constexpr unsigned MIB_TO_BYTES_SHIFT = 20;
    constexpr unsigned PHYSMEM_FRACTION_SHIFT = 2; // physmem / 4
    const std::uint64_t physmem = ::lzma_physmem();
    mt.memlimit_threading =
        physmem == 0 ? (XZ_MEMLIMIT_FALLBACK_MIB << MIB_TO_BYTES_SHIFT) : (physmem >> PHYSMEM_FRACTION_SHIFT);

    const lzma_ret initRet = ::lzma_stream_decoder_mt(&strm, &mt);
    if (initRet != LZMA_OK)
    {
        throw IoError(
            fmt::format(
                "Failed to init xz decoder for '{}' (code {})",
                internal::PathToUtf8(sourcePath),
                static_cast<int>(initRet)
            )
        );
    }
    class XzGuard
    {
    public:
        explicit XzGuard(lzma_stream *s) noexcept
            : mStream(s)
        {
        }
        ~XzGuard() noexcept
        {
            ::lzma_end(mStream);
        }
        XzGuard(const XzGuard &) = delete;
        XzGuard &operator=(const XzGuard &) = delete;
        XzGuard(XzGuard &&) = delete;
        XzGuard &operator=(XzGuard &&) = delete;

    private:
        lzma_stream *mStream;
    };
    const XzGuard guard(&strm);

    std::vector<std::uint8_t> inBuf(INPUT_BLOCK_SIZE);
    std::vector<std::uint8_t> outBuf(OUTPUT_BLOCK_SIZE);

    std::size_t consumed = 0;
    lzma_ret ret = LZMA_OK;
    lzma_action action = LZMA_RUN;
    while (ret != LZMA_STREAM_END)
    {
        if (strm.avail_in == 0 && action == LZMA_RUN)
        {
            in.read(reinterpret_cast<char *>(inBuf.data()), static_cast<std::streamsize>(inBuf.size()));
            const auto gotSigned = in.gcount();
            if (gotSigned < 0)
            {
                throw IoError(fmt::format("Failed to read from '{}'", internal::PathToUtf8(sourcePath)));
            }
            strm.next_in = inBuf.data();
            strm.avail_in = static_cast<std::size_t>(gotSigned);
            if (in.eof() || gotSigned == 0)
            {
                action = LZMA_FINISH;
            }
            consumed += static_cast<std::size_t>(gotSigned);
        }

        // Poll between decoder calls, not only between input reads.
        ObservePoll(consumed, totalBytesIn, progress, stopToken);

        strm.next_out = outBuf.data();
        strm.avail_out = outBuf.size();
        ret = ::lzma_code(&strm, action);
        if (ret != LZMA_OK && ret != LZMA_STREAM_END)
        {
            throw FormatError(
                fmt::format(
                    "xz decode error on '{}' at input byte {} (code {})",
                    internal::PathToUtf8(sourcePath),
                    consumed,
                    static_cast<int>(ret)
                )
            );
        }
        const std::size_t produced = outBuf.size() - strm.avail_out;
        out.Append(outBuf.data(), produced);
    }
}

// --- zstd --------------------------------------------------------------

void DecodeZstd(
    std::ifstream &in,
    Output &out,
    const std::filesystem::path &sourcePath,
    std::size_t totalBytesIn,
    const DecompressedFile::ProgressCallback &progress,
    const StopToken &stopToken
)
{
    ZSTD_DCtx *dctx = ::ZSTD_createDCtx();
    if (dctx == nullptr)
    {
        throw IoError(fmt::format("Failed to create zstd DCtx for '{}'", internal::PathToUtf8(sourcePath)));
    }
    class ZstdGuard
    {
    public:
        explicit ZstdGuard(ZSTD_DCtx *ctx) noexcept
            : mCtx(ctx)
        {
        }
        ~ZstdGuard() noexcept
        {
            (void)::ZSTD_freeDCtx(mCtx);
        }
        ZstdGuard(const ZstdGuard &) = delete;
        ZstdGuard &operator=(const ZstdGuard &) = delete;
        ZstdGuard(ZstdGuard &&) = delete;
        ZstdGuard &operator=(ZstdGuard &&) = delete;

    private:
        ZSTD_DCtx *mCtx;
    };
    const ZstdGuard guard(dctx);

    std::vector<char> inBuf(INPUT_BLOCK_SIZE);
    std::vector<char> outBuf(OUTPUT_BLOCK_SIZE);

    std::size_t consumed = 0;
    std::size_t lastResult = 0;

    while (true)
    {
        in.read(inBuf.data(), static_cast<std::streamsize>(inBuf.size()));
        const auto gotSigned = in.gcount();
        if (gotSigned < 0)
        {
            throw IoError(fmt::format("Failed to read from '{}'", internal::PathToUtf8(sourcePath)));
        }
        if (gotSigned == 0)
        {
            break;
        }

        consumed += static_cast<std::size_t>(gotSigned);

        ZSTD_inBuffer input{.src = inBuf.data(), .size = static_cast<std::size_t>(gotSigned), .pos = 0};
        while (input.pos < input.size)
        {
            // Poll between decoder calls for highly compressed frames.
            ObservePoll(consumed, totalBytesIn, progress, stopToken);
            ZSTD_outBuffer output{.dst = outBuf.data(), .size = outBuf.size(), .pos = 0};
            const std::size_t result = ::ZSTD_decompressStream(dctx, &output, &input);
            if (::ZSTD_isError(result) != 0U)
            {
                throw FormatError(
                    fmt::format(
                        "zstd decode error on '{}' at input byte {} ({})",
                        internal::PathToUtf8(sourcePath),
                        (consumed - static_cast<std::size_t>(gotSigned)) + input.pos,
                        ::ZSTD_getErrorName(result)
                    )
                );
            }
            out.Append(output.dst, output.pos);
            lastResult = result;
        }

        if (in.eof())
        {
            break;
        }
    }
    if (lastResult != 0)
    {
        // A non-zero result at EOF means truncated input, because the last frame was not fully consumed.
        throw FormatError(
            fmt::format(
                "Unexpected EOF in zstd stream '{}' at input byte {}", internal::PathToUtf8(sourcePath), consumed
            )
        );
    }
}

} // namespace

namespace internal
{

InputInfo InspectInput(const std::filesystem::path &input)
{
    std::error_code ec;
    // The flag cast in MSVC <filesystem> trips the enum cast check of the clang analyzer.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    if (!std::filesystem::exists(input, ec) || ec)
    {
        throw IoError(fmt::format("File '{}' does not exist", PathToUtf8(input)));
    }
    // MSVC gives a folder a size of zero instead of an error, so it would pass as an empty file.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    if (std::filesystem::is_directory(input, ec))
    {
        throw IoError(fmt::format("'{}' is a folder, not a file", PathToUtf8(input)));
    }
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto size = std::filesystem::file_size(input, ec);
    if (ec)
    {
        throw IoError(fmt::format("Failed to stat '{}'", PathToUtf8(input)), ec);
    }
    InputInfo info{.size = static_cast<std::size_t>(size)};
    if (info.size != 0)
    {
        const std::vector<std::uint8_t> magic = ReadMagic(input, MAGIC_MAX_BYTES);
        info.codec = DetectCodec({magic.data(), magic.size()});
    }
    return info;
}

void DecompressInto(
    const std::filesystem::path &input,
    DecompressedFile::Codec codec,
    const std::function<void(std::string_view)> &write,
    const DecompressLimits &limits,
    const DecompressedFile::ProgressCallback &progress,
    const StopToken &stopToken
)
{
    using Codec = DecompressedFile::Codec;
    std::error_code ec;
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto totalBytesIn = static_cast<std::size_t>(std::filesystem::file_size(input, ec));
    if (ec)
    {
        throw IoError(fmt::format("Failed to stat '{}'", PathToUtf8(input)), ec);
    }
    std::ifstream in(input, std::ios::binary);
    if (!in.is_open())
    {
        throw IoError(fmt::format("Failed to open '{}' for decompression", PathToUtf8(input)));
    }

    Output out(write, input, limits.maxDecompressedBytes);
    switch (codec)
    {
    case Codec::Gzip:
        DecodeGzip(in, out, input, totalBytesIn, progress, stopToken);
        break;
    case Codec::Bzip2:
        DecodeBzip2(in, out, input, totalBytesIn, progress, stopToken);
        break;
    case Codec::Xz:
        DecodeXz(in, out, input, totalBytesIn, progress, stopToken);
        break;
    case Codec::Zstd:
        DecodeZstd(in, out, input, totalBytesIn, progress, stopToken);
        break;
    case Codec::None:
        assert(false && "DecompressInto needs a compressed input");
        break;
    }
}

} // namespace internal

DecompressedFile::Codec DecompressedFile::SniffCodec(const std::filesystem::path &input) noexcept
{
    std::error_code ec;
    // An empty, missing, directory or unreadable input gives None. file_size sets ec for all three failure cases.
    // The flag cast in MSVC <filesystem> trips the enum cast check of the clang analyzer.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto size = std::filesystem::file_size(input, ec);
    if (ec || size == 0)
    {
        return Codec::None;
    }
    const std::vector<std::uint8_t> magic = TryReadMagic(input, MAGIC_MAX_BYTES);
    if (magic.empty())
    {
        return Codec::None;
    }
    return DetectCodec({magic.data(), magic.size()});
}

DecompressedFile::Codec DecompressedFile::CodecOfHead(std::string_view head) noexcept
{
    return DetectCodec({reinterpret_cast<const std::uint8_t *>(head.data()), head.size()});
}

std::string_view CodecName(DecompressedFile::Codec codec) noexcept
{
    using Codec = DecompressedFile::Codec;
    switch (codec)
    {
    case Codec::None:
        return "none";
    case Codec::Gzip:
        return "gzip";
    case Codec::Bzip2:
        return "bzip2";
    case Codec::Xz:
        return "xz";
    case Codec::Zstd:
        return "zstd";
    }
    return "unknown";
}

} // namespace loglib
