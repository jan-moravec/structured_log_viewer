/**
 * @brief Compresses bytes in memory, to build the compressed input of a test.
 *
 * The tests of the decompressors, of file loading and of the CLI need a compressed stream without a compressed file in
 * the repository. Compress makes one with the codec library that loglib decodes with. It is in its own static library,
 * test_compression, so a target that needs no codec does not link any.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace test_common
{

/** @brief The compressed formats that Compress writes. */
enum class Codec : std::uint8_t
{
    /** @brief A gzip stream. */
    Gzip,
    /** @brief A bzip2 stream. */
    Bzip2,
    /** @brief An xz stream with a CRC64 check. */
    Xz,
    /** @brief A zstd frame. */
    Zstd,
};

/**
 * @brief Compresses bytes in one call, with the codec library that loglib decodes with.
 *
 * Without a level it uses 6 for gzip, 9 for bzip2, preset 3 for xz and 3 for zstd. Throws std::runtime_error when the
 * codec fails.
 */
[[nodiscard]] std::string Compress(Codec codec, std::string_view bytes, std::optional<int> level = std::nullopt);

} // namespace test_common
