#include "loglib/parse/format_detection.hpp"

#include "loglib/parse/internal/format_parsers.hpp"
#include "loglib/parse/internal/regex_compiled_pattern.hpp"
#include "loglib/parse/internal/regex_probe.hpp"

#include <cstddef>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace loglib
{

std::string ReadProbeHead(const std::filesystem::path &file, std::size_t budget)
{
    std::ifstream stream(file, std::ios::binary);
    if (!stream.is_open())
    {
        return {};
    }

    std::string head;
    head.resize(budget);
    stream.read(head.data(), static_cast<std::streamsize>(budget));
    const auto got = stream.gcount();
    if (got <= 0)
    {
        return {};
    }
    head.resize(static_cast<std::size_t>(got));
    return head;
}

std::optional<FormatSpec> DetectFormat(std::string_view sample, const RegexTemplateCatalog &catalog)
{
    if (sample.empty())
    {
        return std::nullopt;
    }

    // Probe specific formats before generic CSV: JSON, logfmt, regex templates, then CSV.
    if (internal::LooksLikeJson(sample))
    {
        return FormatSpec{.format = LogFormat::Json};
    }
    if (internal::LooksLikeLogfmt(sample))
    {
        return FormatSpec{.format = LogFormat::Logfmt, .continuation = ContinuationMode::Indented};
    }
    if (const RegexTemplate *tmpl = catalog.Detect(sample); tmpl != nullptr)
    {
        return FormatSpec{.format = LogFormat::Regex, .regex = tmpl->regex, .continuation = tmpl->continuation};
    }
    if (internal::LooksLikeCsv(sample))
    {
        return FormatSpec{.format = LogFormat::Csv};
    }
    return std::nullopt;
}

bool SampleFitsFormat(std::string_view sample, const FormatSpec &spec)
{
    switch (spec.format)
    {
    case LogFormat::Json:
        return internal::LooksLikeJson(sample);
    case LogFormat::Logfmt:
        return internal::LooksLikeLogfmt(sample);
    case LogFormat::Csv:
        return internal::LooksLikeCsv(sample);
    case LogFormat::Regex:
    {
        if (spec.regex.pattern.empty())
        {
            return false;
        }
        internal::CompiledPattern compiled;
        ValidationError error;
        if (!compiled.Compile(spec.regex.pattern, error))
        {
            return false;
        }
        const std::vector<std::string> lines = internal::CollectProbeLines(sample);
        return internal::PatternFitsLines(compiled, lines);
    }
    }
    return false;
}

} // namespace loglib
