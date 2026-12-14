#include "loglib/parse/regex_pattern_checks.hpp"

#include "loglib/parse/internal/regex_compiled_pattern.hpp"
#include "loglib/parse/internal/regex_probe.hpp"
#include "loglib/parse/internal/regex_setup.hpp"

#include <string_view>
#include <utility>

namespace loglib
{

std::expected<void, ValidationError> ValidateRegexPattern(std::string_view pattern)
{
    auto compiled = internal::CompileRegexPattern(pattern);
    if (!compiled)
    {
        return std::unexpected(std::move(compiled.error()));
    }
    return {};
}

std::expected<void, ValidationError> ValidateHeaderAnchor(std::string_view anchor)
{
    auto compiled = internal::CompileHeaderAnchor(anchor);
    if (!compiled)
    {
        return std::unexpected(std::move(compiled.error()));
    }
    return {};
}

bool PatternMatchesLine(std::string_view pattern, std::string_view line)
{
    if (pattern.empty())
    {
        return false;
    }
    internal::CompiledPattern compiled;
    ValidationError ignoredError;
    if (!compiled.Compile(pattern, ignoredError))
    {
        return false;
    }
    return internal::MatchesWholeLine(compiled, line);
}

} // namespace loglib
