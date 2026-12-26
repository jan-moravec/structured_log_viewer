#include "commands.hpp"

#include "console.hpp"
#include "diagnostics.hpp"
#include "json_report.hpp"
#include "text_table.hpp"
#include "text_util.hpp"

#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/parse/regex_templates.hpp>
#include <loglib/support/user_paths.hpp>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

namespace slp
{

// Report structs have external linkage: glaze reflects member names
// through templates that MSVC cannot instantiate for internal types.
namespace reports
{
// NOLINTBEGIN(misc-use-internal-linkage)

/** @brief One parser in `slp formats --output-format json`. */
struct ParserEntry
{
    std::string id;
    std::string description;
};

/** @brief One regex template in `slp formats --output-format json`. */
struct TemplateEntry
{
    std::string slug;
    std::string name;
    std::string continuationMode;
    std::string description;
    int priority = 0;
    std::string source;
    std::optional<std::string> shadows;
};

/** @brief The `slp formats --output-format json` report. */
struct FormatsReport
{
    std::vector<ParserEntry> parsers;
    std::vector<TemplateEntry> templates;
};

// NOLINTEND(misc-use-internal-linkage)

} // namespace reports

namespace
{

using reports::FormatsReport;
using reports::TemplateEntry;

constexpr int MAX_CLOSEST = 5;
constexpr int CLOSE_DISTANCE = 3;

struct ListedTemplate
{
    std::string slug;
    std::string name;
    std::string continuation;
    std::string description;
    int priority = 0;
    bool user = false;
    std::string shadows;
    /** The template itself, which --show prints. */
    loglib::RegexTemplate definition;
};

[[nodiscard]] std::string FirstLine(std::string_view text)
{
    const auto end = text.find_first_of("\r\n");
    if (end == std::string_view::npos)
    {
        return std::string(text);
    }
    return std::string(text.substr(0, end));
}

[[nodiscard]] int EditDistance(std::string_view left, std::string_view right)
{
    std::vector<int> previous(right.size() + 1);
    std::vector<int> current(right.size() + 1);
    for (std::size_t column = 0; column < previous.size(); ++column)
    {
        previous[column] = static_cast<int>(column);
    }
    for (std::size_t row = 1; row <= left.size(); ++row)
    {
        current[0] = static_cast<int>(row);
        for (std::size_t column = 1; column <= right.size(); ++column)
        {
            const int substitution = left[row - 1] == right[column - 1] ? 0 : 1;
            current[column] =
                std::min({current[column - 1] + 1, previous[column] + 1, previous[column - 1] + substitution});
        }
        previous.swap(current);
    }
    return previous.back();
}

[[nodiscard]] std::string ContinuationOf(const loglib::RegexTemplate &tmpl)
{
    return std::string(loglib::ContinuationModeName(tmpl.continuation));
}

[[nodiscard]] std::vector<ListedTemplate> BuiltinList()
{
    std::vector<ListedTemplate> listed;
    const loglib::RegexTemplateCatalog &catalog = loglib::RegexTemplateCatalog::Builtin();
    const std::span<const loglib::RegexTemplate> builtins = catalog.Builtins();
    const std::span<const std::string> slugs = catalog.BuiltinSlugs();
    for (std::size_t i = 0; i < builtins.size(); ++i)
    {
        ListedTemplate row;
        row.slug = slugs[i];
        row.name = builtins[i].name;
        row.continuation = ContinuationOf(builtins[i]);
        row.description = builtins[i].description;
        row.priority = builtins[i].priority;
        row.definition = builtins[i];
        listed.push_back(std::move(row));
    }
    return listed;
}

[[nodiscard]] std::string ShadowedSlug(const std::vector<ListedTemplate> &builtins, std::string_view name)
{
    for (const ListedTemplate &builtin : builtins)
    {
        if (builtin.name == name)
        {
            return builtin.slug;
        }
    }
    return {};
}

struct UserLoad
{
    std::vector<ListedTemplate> templates;
    std::vector<std::string> warnings;
};

UserLoad LoadUser(const std::filesystem::path &directory, const std::vector<ListedTemplate> &builtins)
{
    UserLoad loaded;
    std::error_code error;
    if (!std::filesystem::is_directory(directory, error) || error)
    {
        return loaded;
    }

    std::vector<std::filesystem::path> files;
    for (const std::filesystem::directory_entry &entry : std::filesystem::directory_iterator(directory, error))
    {
        if (error)
        {
            loaded.warnings.push_back("could not read template directory '" + directory.string() + "'.");
            return loaded;
        }
        if (!entry.is_regular_file() || !EqualsIgnoreCase(entry.path().extension().string(), ".json"))
        {
            continue;
        }
        files.push_back(entry.path());
    }
    std::ranges::sort(files);

    for (const std::filesystem::path &path : files)
    {
        const std::ifstream input(path, std::ios::binary);
        if (!input)
        {
            loaded.warnings.push_back("skipped unreadable template '" + path.filename().string() + "'.");
            continue;
        }
        std::ostringstream buffer;
        buffer << input.rdbuf();
        try
        {
            loglib::RegexTemplate tmpl = loglib::ParseRegexTemplate(buffer.str());
            ListedTemplate row;
            row.slug = path.stem().string();
            row.name = tmpl.name;
            row.continuation = ContinuationOf(tmpl);
            row.description = tmpl.description;
            row.priority = tmpl.priority;
            row.user = true;
            row.shadows = ShadowedSlug(builtins, tmpl.name);
            row.definition = std::move(tmpl);
            loaded.templates.push_back(std::move(row));
        }
        catch (const std::exception &ex)
        {
            loaded.warnings.push_back("skipped template '" + path.filename().string() + "': " + ex.what());
        }
    }
    return loaded;
}

[[nodiscard]] std::string ClosestSlugs(const std::vector<ListedTemplate> &catalog, std::string_view wanted)
{
    const std::string needle = AsciiLower(wanted);
    struct Candidate
    {
        int distance = 0;
        std::string slug;
    };
    std::vector<Candidate> candidates;
    for (const ListedTemplate &row : catalog)
    {
        const std::string slug = AsciiLower(row.slug);
        const int distance = EditDistance(needle, slug);
        const bool contains = slug.contains(needle) || needle.contains(slug);
        if (distance <= CLOSE_DISTANCE || contains)
        {
            candidates.push_back(Candidate{.distance = distance, .slug = row.slug});
        }
    }
    std::ranges::sort(candidates, [](const Candidate &lhs, const Candidate &rhs) {
        if (lhs.distance != rhs.distance)
        {
            return lhs.distance < rhs.distance;
        }
        return lhs.slug < rhs.slug;
    });
    if (static_cast<int>(candidates.size()) > MAX_CLOSEST)
    {
        candidates.resize(static_cast<std::size_t>(MAX_CLOSEST));
    }
    std::string joined;
    for (const Candidate &candidate : candidates)
    {
        if (!joined.empty())
        {
            joined += ", ";
        }
        joined += candidate.slug;
    }
    return joined;
}

/** Finds a row by its slug, in any letter case as --regex-template does. The spelling as typed wins. */
[[nodiscard]] const ListedTemplate *FindSlug(const std::vector<ListedTemplate> &rows, std::string_view slug)
{
    auto found = std::ranges::find(rows, slug, &ListedTemplate::slug);
    if (found == rows.end())
    {
        found =
            std::ranges::find_if(rows, [slug](const ListedTemplate &row) { return EqualsIgnoreCase(row.slug, slug); });
    }
    return found == rows.end() ? nullptr : &*found;
}

/** Prints the template that --show names as JSON. A user template comes first with --user and last without it. */
[[nodiscard]] ExitCode ShowTemplate(
    const std::string &slug,
    bool userFirst,
    const std::vector<ListedTemplate> &builtins,
    const std::vector<ListedTemplate> &users,
    const Console &console
)
{
    const ListedTemplate *found = FindSlug(userFirst ? users : builtins, slug);
    if (found == nullptr)
    {
        found = FindSlug(userFirst ? builtins : users, slug);
    }
    if (found != nullptr)
    {
        std::string json = loglib::SerializeRegexTemplate(found->definition);
        if (!json.ends_with('\n'))
        {
            json.push_back('\n');
        }
        return console.Print(json);
    }

    std::vector<ListedTemplate> all = builtins;
    all.insert(all.end(), users.begin(), users.end());
    const std::string closest = ClosestSlugs(all, slug);
    std::string message = "unknown template slug '" + slug + "'";
    if (closest.empty())
    {
        message += "; run `slp formats` to list the known slugs.";
    }
    else
    {
        message += "; closest matches are " + closest + ".";
    }
    return console.Report(console.Fail(ExitCode::Usage, message));
}

[[nodiscard]] std::string RenderText(
    const std::vector<ListedTemplate> &builtins, const std::vector<ListedTemplate> &users
)
{
    TextTable parsers({}, "  ");
    parsers.AddRow(
        {"auto",
         "Detect the format from the file, or from a short sniff for stdin and network sources. JSON Lines is the "
         "fallback. This is the default."}
    );
    parsers.AddRow({"json", "JSON Lines, one object per line."});
    parsers.AddRow({"logfmt", "logfmt key=value lines."});
    parsers.AddRow({"csv", "Comma-separated values."});
    parsers.AddRow({"regex", "A PCRE2 pattern with named captures, or a regex template selected by slug."});

    auto templates = [](const std::vector<ListedTemplate> &rows, bool showUser) {
        TextTable table({}, "  ");
        for (const ListedTemplate &row : rows)
        {
            std::string description = FirstLine(row.description);
            if (showUser)
            {
                description += "  priority " + std::to_string(row.priority);
                if (!row.shadows.empty())
                {
                    description += ", shadows " + row.shadows;
                }
            }
            table.AddRow({row.slug, row.name, row.continuation, std::move(description)});
        }
        return table.Render();
    };

    std::string out = "Parsers\n" + parsers.Render() + "\nBuilt-in regex templates\n" + templates(builtins, false);
    if (!users.empty())
    {
        out += "\nUser regex templates\n" + templates(users, true);
    }
    return out;
}

[[nodiscard]] std::string RenderJson(
    const std::vector<ListedTemplate> &builtins, const std::vector<ListedTemplate> &users
)
{
    FormatsReport report;
    report.parsers = {
        {.id = "auto", .description = "Detect the format. JSON Lines is the fallback. This is the default."},
        {.id = "json", .description = "JSON Lines, one object per line."},
        {.id = "logfmt", .description = "logfmt key=value lines."},
        {.id = "csv", .description = "Comma-separated values."},
        {.id = "regex", .description = "A PCRE2 pattern with named captures, or a regex template."},
    };
    for (const auto *rows : {&builtins, &users})
    {
        for (const ListedTemplate &row : *rows)
        {
            report.templates.push_back(
                TemplateEntry{
                    .slug = row.slug,
                    .name = row.name,
                    .continuationMode = row.continuation,
                    .description = row.description,
                    .priority = row.priority,
                    .source = row.user ? "user" : "builtin",
                    .shadows = row.shadows.empty() ? std::nullopt : std::optional<std::string>(row.shadows),
                }
            );
        }
    }
    return WriteJsonReport(report);
}

} // namespace

ExitCode RunFormats(const FormatsOptions &options, const GlobalOptions &global, Console &console)
{
    const std::vector<ListedTemplate> builtins = BuiltinList();
    const bool loadUser = options.listUserTemplates || options.showSlug.has_value();
    const std::filesystem::path userDirectory = global.templateDir.value_or(loglib::UserRegexTemplateDirectory());
    UserLoad users;
    if (loadUser)
    {
        try
        {
            users = LoadUser(userDirectory, builtins);
        }
        catch (const std::exception &ex)
        {
            users.warnings.push_back(std::string("could not read user templates: ") + ex.what());
        }
    }
    for (const std::string &warning : users.warnings)
    {
        console.Warn(warning);
    }

    if (options.showSlug.has_value())
    {
        return ShowTemplate(*options.showSlug, options.listUserTemplates, builtins, users.templates, console);
    }

    const std::vector<ListedTemplate> listedUsers =
        options.listUserTemplates ? users.templates : std::vector<ListedTemplate>{};
    return console.Print(
        options.outputFormat == ReportFormat::Json ? RenderJson(builtins, listedUsers)
                                                   : RenderText(builtins, listedUsers)
    );
}

} // namespace slp
