// Fuzz target for the logfmt parser, fed through an in-memory line source. Both the multi-line and the single-line mode
// run on every input.

#include "fuzz_common.hpp"
#include "fuzz_targets.hpp"

#include <loglib/parse/parse.hpp>

#include <cstddef>
#include <cstdint>

int loglib::fuzz::FuzzLogfmt(const std::uint8_t *data, std::size_t size)
{
    const loglib::FormatSpec multiline =
        loglib::FormatSpec{.format = loglib::LogFormat::Logfmt, .continuation = loglib::ContinuationMode::Indented};
    loglib::fuzz::ParseBytes(multiline, data, size);

    const loglib::FormatSpec singleLine =
        loglib::FormatSpec{.format = loglib::LogFormat::Logfmt, .continuation = loglib::ContinuationMode::None};
    loglib::fuzz::ParseBytes(singleLine, data, size);
    return 0;
}
