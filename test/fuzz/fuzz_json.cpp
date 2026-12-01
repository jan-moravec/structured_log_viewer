// Fuzz target for the JSON lines parser, fed through an in-memory line source.

#include "fuzz_common.hpp"

#include <loglib/parse/parse.hpp>

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    const loglib::FormatSpec parser = loglib::FormatSpec{.format = loglib::LogFormat::Json};
    loglib::fuzz::ParseBytes(parser, data, size);
    return 0;
}
