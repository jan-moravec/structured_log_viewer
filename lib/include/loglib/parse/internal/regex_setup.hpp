/**
 * @brief The one place that compiles the pattern and the header anchor of a regex parser.
 *
 * The regex parser needs the same checks wherever a pattern comes in: a parse that starts, and the validators that run
 * before a pattern is saved or read. Both call these functions, so a pattern is accepted or refused for the
 * same reason and with the same message everywhere. Only library sources include this header, because it pulls in the
 * PCRE2 C API.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/parse/internal/regex_compiled_pattern.hpp"

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace loglib::internal
{

/**
 * @brief Compiles the pattern of a regex parser.
 *
 * The pattern must not be empty, must compile and must have at least one named group, because the groups become the
 * columns. The error message is the text that a parse reports for it. Compiling happens on the calling thread.
 */
[[nodiscard]] std::expected<CompiledPattern, ValidationError> CompileRegexPattern(std::string_view pattern);

/**
 * @brief Compiles the header anchor of a regex parser.
 *
 * An empty anchor is allowed and gives no pattern, which means that the main pattern decides what a header is. An
 * anchor is only a probe, so it needs no named group. The error message is the text that a parse reports for it.
 */
[[nodiscard]] std::expected<std::optional<CompiledPattern>, ValidationError> CompileHeaderAnchor(
    std::string_view anchor
);

} // namespace loglib::internal
