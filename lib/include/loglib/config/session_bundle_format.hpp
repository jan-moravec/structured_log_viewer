/**
 * @brief The format of a session bundle: its extension, its version, its limits and its metadata line.
 *
 * A session bundle is one zstd-compressed file with the extension slvbundle. Its first line holds metadata: the format
 * version, the row count and the configuration. Every following line is one row as normalized JSON. The writer in
 * output/session_bundle.hpp and the reader behind OpenFileSource and LoadFile in input/file_loading.hpp share the
 * definitions here.
 *
 * This is part of the config module, because the metadata embeds a configuration and both the reading and the writing
 * side need it.
 */
#pragma once

#include "loglib/config/log_configuration.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace loglib
{

/** @brief The file extension of a session bundle. */
inline constexpr const char *SESSION_BUNDLE_EXTENSION = ".slvbundle";

/** @brief The format version this build writes and reads. Any other version is rejected. */
inline constexpr std::uint32_t SESSION_BUNDLE_FORMAT_VERSION = 1;

/** @brief The most rows a bundle may hold. The writer and the reader both enforce it. */
inline constexpr std::uint64_t SESSION_BUNDLE_MAX_ROWS = 1'000'000'000ULL;

/** @brief What the first line of a bundle holds: the format version, the number of rows and the configuration. */
struct SessionBundleMetadata
{
    std::uint32_t formatVersion = 0;
    std::uint64_t rowCount = 0;
    LogConfiguration configuration;
};

/**
 * @brief Reads and checks the first line of a bundle. Throws FormatError if it is not valid, including a format version
 * this build does not read.
 */
[[nodiscard]] SessionBundleMetadata ParseSessionBundleMetadata(std::string_view json);

/**
 * @brief Returns the first line of a bundle in the current format version, without its newline.
 *
 * The configuration is written as it is, so the caller prepares it for the bundle first.
 */
[[nodiscard]] std::string SerializeSessionBundleMetadata(std::uint64_t rowCount, const LogConfiguration &configuration);

/**
 * @brief True if the path has the bundle extension, compared without regard to case.
 *
 * This is the one rule for what a bundle is. It does not open the file, so a file with this extension that is not a
 * valid bundle fails when it is opened, not here.
 */
[[nodiscard]] bool HasSessionBundleExtension(const std::filesystem::path &path);

} // namespace loglib
