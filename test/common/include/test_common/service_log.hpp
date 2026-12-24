/**
 * @brief Writes a JSON Lines file shaped like the log of a real web service, for benchmarks that load whole files.
 *
 * The random records of log_generator.hpp have four fields and go through a JSON tree, which is flexible and slow. The
 * lines here have fifteen fields in a fixed order, about 400 bytes: a time, a level, several names with few values,
 * identifiers that never repeat, a message, numbers, and a nested object. They are formatted straight to the file, so a
 * file of a gigabyte takes seconds. The library benchmarks and the desktop benchmarks load the same file.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace test_common
{

/**
 * @brief Writes a service log of the given number of lines and returns its size in bytes.
 *
 * The same row count gives the same bytes on every run and platform. Throws std::runtime_error when the file cannot be
 * written.
 */
std::uint64_t WriteServiceLog(const std::filesystem::path &path, std::size_t rows);

} // namespace test_common
