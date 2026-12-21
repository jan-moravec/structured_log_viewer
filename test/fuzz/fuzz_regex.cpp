// Fuzz target for the regex parser, fed through an in-memory line source. The pattern is a fixed built-in template with
// indented continuation lines, so the multi-line record code runs as well as the matcher. The input is the log text.

#include "fuzz_common.hpp"
#include "fuzz_targets.hpp"

#include "loglib/config/source_descriptor.hpp"
#include "loglib/parse/regex_template_catalog.hpp"
#include "loglib/parse/regex_templates.hpp"
#include <loglib/parse/parse.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace
{

constexpr std::string_view TEMPLATE_NAME = "Java / log4j / SLF4J Logback";

const loglib::RegexTemplate &MultiLineTemplate()
{
    static const loglib::RegexTemplate FOUND = [] {
        for (const loglib::RegexTemplate &candidate : loglib::RegexTemplateCatalog::Builtin().Builtins())
        {
            if (candidate.name == TEMPLATE_NAME && candidate.continuation == loglib::ContinuationMode::Indented)
            {
                return candidate;
            }
        }
        std::cerr << "built-in multi-line template not found\n";
        std::abort();
    }();
    return FOUND;
}

} // namespace

int loglib::fuzz::FuzzRegex(const std::uint8_t *data, std::size_t size)
{
    // Built once: compiling the pattern for every input would cost more than most parses.
    static const loglib::FormatSpec PARSER = [] {
        const loglib::RegexTemplate &tmpl = MultiLineTemplate();
        return loglib::FormatSpec{.format = loglib::LogFormat::Regex, .regex = tmpl.regex};
    }();
    loglib::fuzz::ParseBytes(PARSER, data, size);
    return 0;
}
