/**
 * @brief The built-in and user regex templates, in the order format detection tries them.
 *
 * A RegexTemplateCatalog is an immutable list of templates in probe order: the built-in ones, then the user's. The
 * built-in templates ship inside the library. Format detection takes a catalog as an argument, so two parts of a
 * program can detect with different template sets at the same time.
 *
 * A catalog is a value. Copies are cheap and share their compiled patterns, and every function on it is safe to call
 * from any thread.
 *
 * This is part of the parse module.
 */
#pragma once

#include "loglib/parse/regex_templates.hpp"

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace loglib
{

/**
 * @brief An immutable list of regex templates in the order detection tries them.
 *
 * Built-in templates come first, sorted by priority, and the extra templates follow, also sorted by priority. The two
 * groups are never mixed, so a careless user priority cannot take a match from a shipped template. The compiled
 * patterns that detection needs are built on the first call to Detect and shared by every copy of the catalog.
 *
 * Pointers returned by a catalog stay valid as long as the catalog or any copy of it lives.
 */
class RegexTemplateCatalog
{
public:
    /** @brief The templates that ship with the library. It is built once and never changes. */
    [[nodiscard]] static const RegexTemplateCatalog &Builtin();

    /**
     * @brief Returns a catalog with the built-in templates followed by extras.
     *
     * Each extra must have a pattern that ValidateRegexPattern accepts, as every template that was read from text does.
     * The extras are sorted by priority, and templates with equal priority keep their order. This catalog is not
     * changed. A catalog made from a catalog that already has extras replaces them.
     */
    [[nodiscard]] RegexTemplateCatalog WithExtras(std::vector<RegexTemplate> extras) const;

    /** @brief Every template in probe order: the built-in ones by priority, then the extras by priority. */
    [[nodiscard]] std::span<const RegexTemplate> Templates() const noexcept;

    /** @brief The built-in templates in probe order. Templates whose embedded JSON cannot be parsed are left out. */
    [[nodiscard]] std::span<const RegexTemplate> Builtins() const noexcept;

    /** @brief The extra templates in probe order. */
    [[nodiscard]] std::span<const RegexTemplate> Extras() const noexcept;

    /**
     * @brief The slug of each built-in template, in the same order as Builtins.
     *
     * The slug is the name of the template's data file without the extension, for example apache_combined. It stays the
     * same when the display name changes, and slp formats prints it.
     */
    [[nodiscard]] std::span<const std::string> BuiltinSlugs() const noexcept;

    /** @brief Finds the template whose pattern is exactly pattern, or null. Use it to name a saved pattern. */
    [[nodiscard]] const RegexTemplate *FindByPattern(std::string_view pattern) const noexcept;

    /** @brief Finds a built-in template by its slug, or null. */
    [[nodiscard]] const RegexTemplate *FindBuiltinBySlug(std::string_view slug) const noexcept;

    /**
     * @brief Returns the first template with auto-detection turned on that matches enough of the sample, or null.
     *
     * The first non-blank lines of the sample must match the whole pattern. At least two lines are needed, so a single
     * line cannot claim a file. At most PROBE_BYTES_BUDGET bytes of the sample are read.
     */
    [[nodiscard]] const RegexTemplate *Detect(std::string_view sample) const;

private:
    struct Data;
    explicit RegexTemplateCatalog(std::shared_ptr<const Data> data) noexcept;

    std::shared_ptr<const Data> mData;
};

} // namespace loglib
