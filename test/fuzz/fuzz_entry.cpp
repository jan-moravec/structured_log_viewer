// Entry point of a libFuzzer build. CMake compiles this file once per target with LOGLIB_FUZZ_FUNCTION set to the
// target's function, so the target files themselves never name the engine.

#include "fuzz_targets.hpp"

#include <cstddef>
#include <cstdint>

#ifndef LOGLIB_FUZZ_FUNCTION
#error "LOGLIB_FUZZ_FUNCTION names the fuzz target and is set by test/fuzz/CMakeLists.txt"
#endif

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size)
{
    return loglib::fuzz::LOGLIB_FUZZ_FUNCTION(data, size);
}
