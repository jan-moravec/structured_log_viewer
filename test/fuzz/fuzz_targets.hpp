/**
 * @brief The fuzz targets as plain functions, so the test binary can replay all of them.
 *
 * Each target takes arbitrary bytes and must not crash, hang, read out of bounds or leak. The libFuzzer build of a
 * target links its file with fuzz_entry.cpp, which turns the function into the engine's entry point. The test binary
 * links every target file and replays the saved inputs through these functions.
 *
 * This is test code. It is not part of the library.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace loglib::fuzz
{

/** @brief The signature every fuzz target has. The return value is always 0, as libFuzzer expects. */
using Target = int (*)(const std::uint8_t *data, std::size_t size);

int FuzzQuery(const std::uint8_t *data, std::size_t size);
int FuzzJson(const std::uint8_t *data, std::size_t size);
int FuzzLogfmt(const std::uint8_t *data, std::size_t size);
int FuzzCsv(const std::uint8_t *data, std::size_t size);
int FuzzRegex(const std::uint8_t *data, std::size_t size);
int FuzzRegexTemplate(const std::uint8_t *data, std::size_t size);
int FuzzLogConfiguration(const std::uint8_t *data, std::size_t size);
int FuzzTimestamp(const std::uint8_t *data, std::size_t size);
int FuzzDecompress(const std::uint8_t *data, std::size_t size);

} // namespace loglib::fuzz
