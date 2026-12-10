#include "loglib/parse/internal/regex_setup.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace loglib::internal
{

std::expected<CompiledPattern, std::string> CompileRegexPattern(std::string_view pattern)
{
    if (pattern.empty())
    {
        return std::unexpected("Regex parser requires a non-empty pattern.");
    }
    CompiledPattern compiled;
    std::string error;
    if (!compiled.Compile(pattern, error))
    {
        return std::unexpected(std::move(error));
    }
    if (!compiled.HasNamedGroups())
    {
        return std::unexpected(
            "Regex pattern has no named capture groups; nothing to put in columns. Use `(?<Name>...)`."
        );
    }
    return compiled;
}

std::expected<std::optional<CompiledPattern>, std::string> CompileHeaderAnchor(std::string_view anchor)
{
    if (anchor.empty())
    {
        return std::optional<CompiledPattern>{};
    }
    CompiledPattern compiled;
    std::string error;
    if (!compiled.Compile(anchor, error))
    {
        return std::unexpected("Header anchor compile failed: " + error);
    }
    return std::optional<CompiledPattern>(std::move(compiled));
}

} // namespace loglib::internal
