/**
 * @brief Opens a session bundle for parsing.
 *
 * OpenFileSource calls this for a path with the bundle extension. The reader takes the metadata line off the
 * decompressed stream and writes the rows to a temporary file.
 *
 * This is part of the input module.
 */
#pragma once

#include "loglib/input/file_loading.hpp"

#include <filesystem>

namespace loglib::internal
{

/**
 * @brief Returns the rows of a bundle as a source that is ready to parse, with the metadata in the bundle member.
 *
 * Throws what OpenFileSource throws. A file that is not zstd, has no complete metadata line, or whose metadata line is
 * longer than 64 MiB gives FormatError.
 */
[[nodiscard]] OpenedFile OpenSessionBundle(const std::filesystem::path &path, const DecompressedFile::Options &options);

} // namespace loglib::internal
