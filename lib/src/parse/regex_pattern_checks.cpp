#include "loglib/parse/regex_pattern_checks.hpp"

#include "loglib/parse/internal/regex_compiled_pattern.hpp"
#include "loglib/parse/internal/regex_probe.hpp"
#include "loglib/parse/internal/regex_setup.hpp"

#include <string>
#include <string_view>

namespace loglib
{

bool ValidateRegexPattern(std::string_view pattern, std::string &errorOut)
{
    const auto compiled = internal::CompileRegexPattern(pattern);
    if (!compiled)
    {
        errorOut = compiled.error();
        return false;
    }
    return true;
}

bool ValidateHeaderAnchor(std::string_view anchor, std::string &errorOut)
{
    // Success is represented by an empty error string.
    errorOut.clear();
    const auto compiled = internal::CompileHeaderAnchor(anchor);
    if (!compiled)
    {
        errorOut = compiled.error();
        return false;
    }
    return true;
}

bool PatternMatchesLine(std::string_view pattern, std::string_view line)
{
    if (pattern.empty())
    {
        return false;
    }
    internal::CompiledPattern compiled;
    std::string ignoredError;
    if (!compiled.Compile(pattern, ignoredError))
    {
        return false;
    }
    return internal::MatchesWholeLine(compiled, line);
}

} // namespace loglib
