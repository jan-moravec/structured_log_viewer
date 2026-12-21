// Fuzz target for the JSON lines parser, fed through an in-memory line source.

#include "fuzz_common.hpp"
#include "fuzz_targets.hpp"

#include <loglib/parse/parse.hpp>

#include <cstddef>
#include <cstdint>

int loglib::fuzz::FuzzJson(const std::uint8_t *data, std::size_t size)
{
    const loglib::FormatSpec format = loglib::FormatSpec{.format = loglib::LogFormat::Json};
    loglib::fuzz::ParseBytes(format, data, size);
    return 0;
}
