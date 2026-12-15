/**
 * @brief A regex template for a common log format, and reading and writing template files.
 *
 * A RegexTemplate pairs a PCRE2 pattern with a name, sample lines and rules for multi-line records. This header parses
 * a template from JSON text, writes one back, and loads a folder of template files. RegexTemplateCatalog, in
 * regex_template_catalog.hpp, holds the built-in and user templates in the order detection tries them.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/config/format_spec.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace loglib
{

/**
 * @brief The priority a user template gets when it does not set one.
 *
 * The built-in templates use priorities from 10 to 30, so a user template always probes after them and leaves room on
 * both sides for users who want to order their own. The template file schema and the editor both use this value.
 */
inline constexpr int USER_TEMPLATE_DEFAULT_PRIORITY = 100;

/**
 * @brief A named PCRE2 pattern that splits one log line into columns.
 *
 * The pattern uses PCRE2 syntax with named groups written as (?<Name>...). Each named group becomes a column whose key
 * is the group name. Anonymous groups are ignored.
 *
 * The sample lines serve two purposes. Format detection matches the pattern against the first lines of a file, and the
 * regex parser tests check that every shipped template parses the lines it advertises.
 *
 * Built-in templates are JSON files, one per template, under lib/data/regex_templates and embedded at build time.
 * User templates are JSON files in the regex_templates folder of the application data directory. They need no build.
 */
struct RegexTemplate
{
    /**
     * @brief The name to show when listing templates. Names must be unique: a user template with the name of a built-in
     * one replaces it.
     */
    std::string name;

    /**
     * @brief The pattern and header anchor of the template. The PCRE2 pattern is compiled once and shared by all parser
     * threads, and each thread keeps its own match data.
     */
    RegexSettings regex;

    /** @brief How lines after the first line of a record join it. A template file that does not set it gets None. */
    ContinuationMode continuation = ContinuationMode::None;

    /**
     * @brief Lines the pattern is known to match. Detection uses them when autoDetect is true, and tests use them as
     * fixtures.
     */
    std::vector<std::string> sampleLines;

    /**
     * @brief Whether detection tries this template on files it does not recognize.
     *
     * A template with this set to false is still offered for manual selection. It is true when a file does not say.
     */
    bool autoDetect = true;

    /**
     * @brief The order in which detection tries templates. Lower values go first, and equal values keep their file
     * order.
     *
     * The built-in priorities put specific patterns before loose ones, so Combined Log Format is tried before Common
     * Log Format. A file that does not set one gets USER_TEMPLATE_DEFAULT_PRIORITY.
     */
    int priority = USER_TEMPLATE_DEFAULT_PRIORITY;

    /**
     * @brief A free-text description of the format: what writes it, what the columns mean, and edge cases.
     *
     * Templates ported from other projects also credit the source and its license here, and the third-party license
     * file is checked against these credits. It may be empty.
     */
    std::string description;
};

/**
 * @brief Reads one template from its JSON text. Fields the text leaves out keep their default.
 *
 * Throws FormatError if the text is not valid JSON or has a key the template does not define, and the message then
 * names the key or the position of the problem. It also throws FormatError if ValidateRegexPattern refuses the pattern
 * or ValidateHeaderAnchor refuses the header anchor, and the message then names the template and says why.
 */
[[nodiscard]] RegexTemplate ParseRegexTemplate(std::string_view content);

/**
 * @brief Writes a template as indented JSON, as saved in a user template file. Throws FormatError if encoding
 * fails.
 */
[[nodiscard]] std::string SerializeRegexTemplate(const RegexTemplate &tmpl);

/**
 * @brief The result of loading a folder of templates.
 *
 * Files are read in file name order. A file that cannot be read or parsed is skipped, and a message about it is added
 * to errors.
 */
struct RegexTemplateLoadResult
{
    std::vector<RegexTemplate> templates;
    std::vector<std::string> errors;
};

/**
 * @brief Loads every JSON template file in a folder.
 *
 * A folder that does not exist gives an empty result and is not created. Each skipped file adds one entry to errors.
 */
[[nodiscard]] RegexTemplateLoadResult LoadRegexTemplatesFromDirectory(const std::filesystem::path &directory);

} // namespace loglib
