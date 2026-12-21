// Fuzz target for the regex template file reader. A template that reads is also written back, and its patterns are
// compiled and run against its sample lines, because a user can save any text as a template.

#include "fuzz_common.hpp"
#include "fuzz_targets.hpp"

#include "loglib/parse/regex_pattern_checks.hpp"
#include "loglib/parse/regex_templates.hpp"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

int loglib::fuzz::FuzzRegexTemplate(const std::uint8_t *data, std::size_t size)
{
    try
    {
        const loglib::RegexTemplate tmpl = loglib::ParseRegexTemplate(loglib::fuzz::AsText(data, size));

        for (const std::string &line : tmpl.sampleLines)
        {
            (void)loglib::PatternMatchesLine(tmpl.regex.pattern, line);
        }

        // The writer must accept everything the reader produced.
        const std::string written = loglib::SerializeRegexTemplate(tmpl);
        (void)loglib::ParseRegexTemplate(written);
    }
    catch (const std::runtime_error &) // NOLINT(bugprone-empty-catch)
    {
        // The documented failure of the reader and the writer.
    }
    return 0;
}
