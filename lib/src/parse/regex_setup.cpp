#include "loglib/parse/internal/regex_setup.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace loglib::internal
{

std::expected<CompiledPattern, ValidationError> CompileRegexPattern(std::string_view pattern)
{
    if (pattern.empty())
    {
        return std::unexpected(ValidationError{.message = "Regex parser requires a non-empty pattern.", .offset = {}});
    }
    CompiledPattern compiled;
    ValidationError error;
    if (!compiled.Compile(pattern, error))
    {
        return std::unexpected(std::move(error));
    }
    if (!compiled.HasNamedGroups())
    {
        return std::unexpected(
            ValidationError{
                .message = "Regex pattern has no named capture groups; nothing to put in columns. Use `(?<Name>...)`.",
                .offset = {},
            }
        );
    }
    return compiled;
}

std::expected<std::optional<CompiledPattern>, ValidationError> CompileHeaderAnchor(std::string_view anchor)
{
    if (anchor.empty())
    {
        return std::optional<CompiledPattern>{};
    }
    CompiledPattern compiled;
    ValidationError error;
    if (!compiled.Compile(anchor, error))
    {
        error.message = "Header anchor compile failed: " + error.message;
        return std::unexpected(std::move(error));
    }
    return std::optional<CompiledPattern>(std::move(compiled));
}

} // namespace loglib::internal
