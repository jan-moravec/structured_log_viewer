/**
 * @brief The format specs that tests and benchmarks parse with.
 *
 * A parse needs a FormatSpec. These helpers make the common ones in one line each, and FindTemplateByName looks up a
 * built-in regex template to take the settings from.
 *
 * This is a test helper. It is not part of the library.
 */
#pragma once

#include <loglib/config/format_spec.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>

#include <string_view>
#include <utility>

namespace loglib_test
{

/** @brief The format spec of JSON lines. */
[[nodiscard]] inline loglib::FormatSpec JsonSpec()
{
    return loglib::FormatSpec{.format = loglib::LogFormat::Json};
}

/** @brief The format spec of logfmt. A record may continue on indented lines when multiline is true. */
[[nodiscard]] inline loglib::FormatSpec LogfmtSpec(bool multiline = true)
{
    return loglib::FormatSpec{
        .format = loglib::LogFormat::Logfmt,
        .continuation = multiline ? loglib::ContinuationMode::Indented : loglib::ContinuationMode::None,
    };
}

/** @brief The format spec of CSV. */
[[nodiscard]] inline loglib::FormatSpec CsvSpec()
{
    return loglib::FormatSpec{.format = loglib::LogFormat::Csv};
}

/** @brief The format spec of a regex format with the given settings and continuation mode. */
[[nodiscard]] inline loglib::FormatSpec RegexSpec(
    loglib::RegexSettings settings, loglib::ContinuationMode continuation = loglib::ContinuationMode::None
)
{
    return loglib::FormatSpec{
        .format = loglib::LogFormat::Regex,
        .regex = std::move(settings),
        .continuation = continuation,
    };
}

/**
 * @brief Finds a built-in regex template by its exact display name.
 *
 * It is a linear scan over about thirty entries, meant for test setup. It returns nullptr when no built-in has the
 * name, so the caller can require a non-null result with a clear message. The round-trip tests of the generators and
 * the regex benchmarks both use it, so they look up the same pattern.
 */
inline const loglib::RegexTemplate *FindTemplateByName(std::string_view name) noexcept
{
    for (const auto &tmpl : loglib::RegexTemplateCatalog::Builtin().Builtins())
    {
        if (tmpl.name == name)
        {
            return &tmpl;
        }
    }
    return nullptr;
}

} // namespace loglib_test
