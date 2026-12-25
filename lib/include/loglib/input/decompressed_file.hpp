/**
 * @brief Reads compressed log files as plain files.
 *
 * DecompressedFile detects gzip, bzip2, xz and zstd files from their first bytes and decompresses them into a temporary
 * file that it owns. EffectivePath returns that file, so the rest of the library can map a compressed log like a normal
 * one. Plain files are returned unchanged. It supports cancellation and a cap on the decompressed size. Failures are
 * reported as exceptions: IoError for a file or temporary file that cannot be read or written, FormatError for corrupt
 * or truncated data, LimitError for the size cap and OperationCancelled for a stop.
 *
 * This is part of the input module, which gets logs into the program.
 */
#pragma once

#include "loglib/core/stop_token.hpp"

#include <jspdlog/jspdlog.h>

#include <cstddef>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>

namespace loglib
{

namespace internal
{
class TempFile;
} // namespace internal

/**
 * @brief A file that can be read as plain bytes, with the temporary copy that makes this possible for a compressed one.
 *
 * Make one with Open. The temporary copy is deleted when the object is destroyed. The object is not thread-safe.
 */
class DecompressedFile
{
public:
    /** @brief The compression format of the input. None means the file is used as it is. */
    enum class Codec
    {
        None,
        Gzip,
        Bzip2,
        Xz,
        Zstd,
    };

    /** @brief How far a decompression has come. */
    struct Progress
    {
        /** @brief Compressed bytes read so far. */
        std::size_t bytesIn = 0;
        /** @brief Size of the compressed file. */
        std::size_t totalBytesIn = 0;
    };

    /** @brief Called between input chunks with the current progress. */
    using ProgressCallback = std::function<void(const Progress &)>;

    /** @brief The default cap on decompressed output, 32 GiB. */
    static constexpr std::size_t DEFAULT_MAX_DECOMPRESSED_BYTES = std::size_t{32} << 30U;

    /** @brief The limits and callbacks of one decompression. */
    struct Options
    {
        /** @brief The most decompressed bytes allowed. Going past it throws LimitError. Zero turns the cap off. */
        std::size_t maxDecompressedBytes = DEFAULT_MAX_DECOMPRESSED_BYTES;

        /** @brief Called between input chunks. May be empty. */
        ProgressCallback progress;

        /** @brief Checked between input chunks. A stop throws OperationCancelled. */
        StopToken stopToken;

        /** @brief Receives the diagnostics of the decompression. The default writes nothing. */
        jspdlog::json_logger logger;
    };

    /** @brief Detects the codec of a file and, if it is compressed, decompresses the whole file into a temporary file.
     */
    [[nodiscard]] static DecompressedFile Open(std::filesystem::path input, const Options &options);

    /** @brief Finds the codec from the first bytes of a file. Plain, empty and unreadable files give Codec::None. */
    [[nodiscard]] static Codec SniffCodec(const std::filesystem::path &input) noexcept;

    /**
     * @brief Finds the codec of data from its first bytes, for a stream such as standard input that has no path. Plain
     * data gives Codec::None.
     */
    [[nodiscard]] static Codec CodecOfHead(std::string_view head) noexcept;

    ~DecompressedFile();

    DecompressedFile(const DecompressedFile &) = delete;
    DecompressedFile &operator=(const DecompressedFile &) = delete;

    /** @brief Takes over the temporary file. The moved-from object may only be destroyed or assigned to. */
    DecompressedFile(DecompressedFile &&other) noexcept;
    DecompressedFile &operator=(DecompressedFile &&other) noexcept;

    /** @brief The path to show to the user. It is always the path that was passed in. */
    [[nodiscard]] const std::filesystem::path &DisplayPath() const noexcept;

    /**
     * @brief The path to read, map or probe. It is the decompressed copy, or the input path if the file was not
     * compressed.
     */
    [[nodiscard]] const std::filesystem::path &EffectivePath() const noexcept;

    /** @brief True if the input was compressed, so that EffectivePath is a decompressed copy. */
    [[nodiscard]] bool WasDecompressed() const noexcept;

    /** @brief The codec found in the file, or None for a plain file. */
    [[nodiscard]] Codec DetectedCodec() const noexcept;

    /** @brief The size of the input file in bytes. */
    [[nodiscard]] std::size_t CompressedSize() const noexcept;

    /** @brief The size of the decompressed copy in bytes, or zero if the file was not decompressed. */
    [[nodiscard]] std::size_t DecompressedSize() const noexcept;

private:
    explicit DecompressedFile(std::filesystem::path input);

    std::filesystem::path mDisplayPath;
    std::filesystem::path mEffectivePath;
    Codec mCodec = Codec::None;
    std::size_t mCompressedSize = 0;
    std::size_t mDecompressedSize = 0;
    /** @brief Holds the decompressed copy. Null for a plain file. */
    std::unique_ptr<internal::TempFile> mTempFile;
};

/** @brief The name of a codec: gzip, bzip2, xz, zstd or none. The view is valid for the whole program. */
[[nodiscard]] std::string_view CodecName(DecompressedFile::Codec codec) noexcept;

} // namespace loglib
