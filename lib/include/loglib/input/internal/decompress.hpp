/**
 * @brief The decompression loop shared by the readers of compressed files.
 *
 * DecompressInto streams the decompressed bytes of a file to a callback. DecompressedFile writes them to a temporary
 * file, and the session bundle reader splits off the metadata line first.
 *
 * This is part of the input module.
 */
#pragma once

#include "loglib/input/decompressed_file.hpp"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string_view>

namespace loglib::internal
{

/** @brief What the head of an input file says about it. */
struct InputInfo
{
    std::size_t size = 0;
    DecompressedFile::Codec codec = DecompressedFile::Codec::None;
};

/** @brief Returns the size and codec of a file. Throws IoError when the file is missing, is a folder or cannot be read.
 */
[[nodiscard]] InputInfo InspectInput(const std::filesystem::path &input);

/** @brief The limits of one decompression. */
struct DecompressLimits
{
    /** @brief The most decompressed bytes allowed. Going past it throws LimitError. Zero turns the cap off. */
    std::size_t maxDecompressedBytes = DecompressedFile::DEFAULT_MAX_DECOMPRESSED_BYTES;
};

/**
 * @brief Decompresses a whole file and passes the bytes to write, in order and on the calling thread.
 *
 * The codec must not be None. Progress and the stop token are checked between input chunks. Exceptions thrown by write
 * pass through. Throws what DecompressedFile::Open throws.
 */
void DecompressInto(
    const std::filesystem::path &input,
    DecompressedFile::Codec codec,
    const std::function<void(std::string_view)> &write,
    const DecompressLimits &limits,
    const DecompressedFile::ProgressCallback &progress,
    const StopToken &stopToken
);

} // namespace loglib::internal
