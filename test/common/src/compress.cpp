#include <test_common/compress.hpp>

#include <bzlib.h>
#include <lzma.h>
#include <zlib.h>
#include <zstd.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace test_common
{

namespace
{

std::string CompressGzip(std::string_view bytes, int level)
{
    z_stream stream{};
    // A window of 15 bits, plus 16 to write the gzip header and trailer.
    if (::deflateInit2(&stream, level, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
    {
        throw std::runtime_error("Compress: deflateInit2 failed");
    }
    std::string out(::deflateBound(&stream, static_cast<uLong>(bytes.size())), '\0');
    // zlib takes a non-const input pointer but does not write through it.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    stream.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(bytes.data()));
    stream.avail_in = static_cast<uInt>(bytes.size());
    stream.next_out = reinterpret_cast<Bytef *>(out.data());
    stream.avail_out = static_cast<uInt>(out.size());
    const int result = ::deflate(&stream, Z_FINISH);
    out.resize(stream.total_out);
    ::deflateEnd(&stream);
    if (result != Z_STREAM_END)
    {
        throw std::runtime_error("Compress: deflate failed");
    }
    return out;
}

std::string CompressBzip2(std::string_view bytes, int blockSize)
{
    // The library asks for at least 1% and 600 bytes more than the input.
    auto size = static_cast<unsigned int>(bytes.size() + (bytes.size() / 100) + 800);
    std::string out(size, '\0');
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    char *input = const_cast<char *>(bytes.data());
    const int result =
        ::BZ2_bzBuffToBuffCompress(out.data(), &size, input, static_cast<unsigned int>(bytes.size()), blockSize, 0, 30);
    if (result != BZ_OK)
    {
        throw std::runtime_error("Compress: BZ2_bzBuffToBuffCompress failed");
    }
    out.resize(size);
    return out;
}

std::string CompressXz(std::string_view bytes, int preset)
{
    std::string out(::lzma_stream_buffer_bound(bytes.size()), '\0');
    std::size_t size = 0;
    const lzma_ret result = ::lzma_easy_buffer_encode(
        static_cast<std::uint32_t>(preset),
        LZMA_CHECK_CRC64,
        nullptr,
        reinterpret_cast<const std::uint8_t *>(bytes.data()),
        bytes.size(),
        reinterpret_cast<std::uint8_t *>(out.data()),
        &size,
        out.size()
    );
    if (result != LZMA_OK)
    {
        throw std::runtime_error("Compress: lzma_easy_buffer_encode failed");
    }
    out.resize(size);
    return out;
}

std::string CompressZstd(std::string_view bytes, int level)
{
    std::string out(::ZSTD_compressBound(bytes.size()), '\0');
    const std::size_t size = ::ZSTD_compress(out.data(), out.size(), bytes.data(), bytes.size(), level);
    if (::ZSTD_isError(size))
    {
        throw std::runtime_error(std::string("Compress: ") + ::ZSTD_getErrorName(size));
    }
    out.resize(size);
    return out;
}

} // namespace

std::string Compress(Codec codec, std::string_view bytes, std::optional<int> level)
{
    switch (codec)
    {
    case Codec::Gzip:
        return CompressGzip(bytes, level.value_or(6));
    case Codec::Bzip2:
        return CompressBzip2(bytes, level.value_or(9));
    case Codec::Xz:
        return CompressXz(bytes, level.value_or(3));
    case Codec::Zstd:
        return CompressZstd(bytes, level.value_or(3));
    }
    throw std::runtime_error("Compress: unknown codec");
}

} // namespace test_common
