/**
 * @brief JSON field names for regex templates.
 *
 * This header tells the JSON library how to read and write RegexTemplate. Only the files that serialize templates
 * include it.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/config/internal/log_configuration_glaze_meta.hpp"
#include "loglib/parse/regex_templates.hpp"

#include <glaze/glaze.hpp>
#include <array>

// The name value is required by the JSON library's reflection.
// NOLINTBEGIN(readability-identifier-naming)

template <> struct glz::meta<loglib::RegexTemplate>
{
    using T = loglib::RegexTemplate;

    /** @brief A template file keeps its flat keys. They map onto the nested settings of the template. */
    static constexpr auto readPattern = [](T &self, std::string value) { self.regex.pattern = std::move(value); };
    static constexpr auto writePattern = [](const T &self) { return self.regex.pattern; };
    static constexpr auto readHeaderAnchor = [](T &self, std::string value) {
        self.regex.headerAnchor = std::move(value);
    };
    static constexpr auto writeHeaderAnchor = [](const T &self) { return self.regex.headerAnchor; };

    /** @brief A field missing from the file keeps the default that RegexTemplate declares. */
    static constexpr auto value = object(
        "name",
        &T::name,
        "pattern",
        glz::custom<readPattern, writePattern>,
        "sampleLines",
        &T::sampleLines,
        "autoDetect",
        &T::autoDetect,
        "priority",
        &T::priority,
        "description",
        &T::description,
        "continuationMode",
        &T::continuation,
        "headerAnchor",
        glz::custom<readHeaderAnchor, writeHeaderAnchor>
    );
};
// NOLINTEND(readability-identifier-naming)
