#include "session_config.hpp"

#include "cli_filter.hpp"
#include "diagnostics.hpp"
#include "platform.hpp"
#include "text_util.hpp"

#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/input/source_plan.hpp>
#include <loglib/query/filter_compile.hpp>

#include <algorithm>
#include <cctype>
#include <exception>
#include <format>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace slp
{

namespace
{

[[nodiscard]] Failure SessionFail(std::string_view command, std::string_view sentence)
{
    return MakeFailure(ExitCode::Usage, command, sentence);
}

/** @brief First line of @p text with trailing sentence punctuation removed. */
[[nodiscard]] std::string FirstSentence(std::string_view text)
{
    const std::size_t newline = text.find('\n');
    if (newline != std::string_view::npos)
    {
        text = text.substr(0, newline);
    }
    while (!text.empty() && (text.back() == '.' || std::isspace(static_cast<unsigned char>(text.back())) != 0))
    {
        text.remove_suffix(1);
    }
    return std::string(text);
}

/** @brief Parses `--sort` as `column[:asc|:desc]` against @p columns. */
[[nodiscard]] std::expected<SortChoice, Failure> ParseSortFlag(
    std::string_view spec, const std::vector<loglib::Column> &columns, std::string_view command
)
{
    SortChoice choice;
    const std::size_t colon = spec.rfind(':');
    if (colon != std::string_view::npos)
    {
        const std::string_view direction = spec.substr(colon + 1);
        if (EqualsIgnoreCase(direction, "asc"))
        {
            spec = spec.substr(0, colon);
        }
        else if (EqualsIgnoreCase(direction, "desc"))
        {
            choice.direction = loglib::SortDirection::Descending;
            spec = spec.substr(0, colon);
        }
    }
    const int index = FindColumnByName(columns, spec);
    if (index < 0)
    {
        return std::unexpected(SessionFail(
            command,
            std::format("unresolvable sort column '{}'; available columns are {}.", spec, AvailableColumnList(columns))
        ));
    }
    choice.columnIndex = static_cast<std::size_t>(index);
    return choice;
}

/** Finds the table indices of the --columns names, in the order given. Unknown names are an error or left out. */
[[nodiscard]] std::expected<std::vector<std::size_t>, Failure> ParseColumnsFlag(
    std::string_view spec, const std::vector<loglib::Column> &columns, std::string_view command, bool skipUnknown
)
{
    std::vector<std::size_t> indices;
    for (const std::string &name : SplitCsv(spec))
    {
        const int index = FindColumnByName(columns, name);
        if (index < 0 && skipUnknown)
        {
            continue;
        }
        if (index < 0)
        {
            return std::unexpected(SessionFail(
                command,
                std::format("unresolvable column '{}'; available columns are {}.", name, AvailableColumnList(columns))
            ));
        }
        indices.push_back(static_cast<std::size_t>(index));
    }
    return indices;
}

[[nodiscard]] std::string AbsoluteGenericPath(const std::filesystem::path &path)
{
    std::error_code ec;
    std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    if (ec)
    {
        absolute = path;
    }
    // UTF-8 keeps non-ASCII names intact on Windows, where generic_string would use the system code page.
    const std::u8string utf8 = absolute.lexically_normal().generic_u8string();
    return {utf8.begin(), utf8.end()};
}

/**
 * @brief Builds the persisted source from the sources the user typed.
 *
 * Paths are made absolute with forward slashes, which is the form the GUI saves. Each locator gets its key from
 * AppendLocator. Stdin is skipped.
 */
[[nodiscard]] std::optional<loglib::SourceDescriptor> BuildSavedSource(
    const InputOptions &input, const GlobalOptions &global, const LoadedTable &loaded
)
{
    loglib::SourceDescriptor source;
    for (const SourceSpec &spec : input.sources)
    {
        if (spec.kind != SourceKind::Path && spec.kind != SourceKind::Bundle)
        {
            continue;
        }
        loglib::AppendLocator(source, AbsoluteGenericPath(spec.path));
    }
    if (source.locators.empty())
    {
        return std::nullopt;
    }
    source.kind = loglib::SourceDescriptor::Kind::File;
    if (loaded.format)
    {
        source.format = *loaded.format;
    }
    source.followRotationSiblings = !global.noRotationHistory;
    return source;
}

/** Every file that the sources load, with the rotated siblings that are found next to them. */
[[nodiscard]] std::vector<std::filesystem::path> LoadedFiles(const InputOptions &input, const GlobalOptions &global)
{
    std::vector<std::filesystem::path> files;
    std::vector<std::filesystem::path> paths;
    for (const SourceSpec &source : input.sources)
    {
        if (source.kind == SourceKind::Path)
        {
            paths.push_back(source.path);
        }
        else if (source.kind == SourceKind::Bundle)
        {
            files.push_back(source.path);
        }
    }
    loglib::FilePlanOptions options;
    options.rotationHistory = !global.noRotationHistory;
    for (loglib::PlannedFile &planned : loglib::PlanFiles(paths, options))
    {
        files.push_back(std::move(planned.path));
    }
    return files;
}

[[nodiscard]] std::optional<Failure> WriteOne(
    const loglib::LogConfiguration &configuration, const std::filesystem::path &path, loglib::SaveScope scope
)
{
    try
    {
        loglib::SaveConfiguration(configuration, path, scope);
    }
    catch (const std::exception &ex)
    {
        return MakeFailure(
            ExitCode::Output,
            {},
            std::format("could not write configuration '{}': {}.", path.string(), FirstSentence(ex.what()))
        );
    }
    return std::nullopt;
}

} // namespace

std::expected<loglib::LogConfiguration, std::string> LoadConfigFile(const std::filesystem::path &path)
{
    loglib::LogConfiguration configuration;
    try
    {
        configuration = loglib::LoadConfiguration(path);
    }
    catch (const std::exception &ex)
    {
        return std::unexpected(
            std::format("could not read configuration '{}': {}.", path.string(), FirstSentence(ex.what()))
        );
    }
    configuration.source.reset();
    return configuration;
}

std::optional<Failure> CheckLoadedFilter(
    const FilterOptions &filter,
    const EffectiveSession &session,
    const loglib::LogTable &table,
    std::string_view command
)
{
    if (table.RowCount() == 0)
    {
        return std::nullopt;
    }
    const std::vector<std::string> problems = loglib::FindFilterProblems(session.expression, table.Layout());
    if (problems.empty())
    {
        return std::nullopt;
    }
    const std::string_view origin = filter.filters.empty() ? "configuration filter" : "--filter";
    return MakeFailure(ExitCode::Usage, command, std::format("{}: {}.", origin, problems.front()));
}

std::expected<EffectiveSession, Failure> ApplySessionConfiguration(
    const FilterOptions &filter,
    const ViewOptions &view,
    const loglib::SessionView &seed,
    const loglib::LogTable &table,
    const RuntimeContext &runtime,
    std::string_view command
)
{
    EffectiveSession session;
    session.configuration.columns = table.Layout().Columns();
    session.configuration.view = seed;
    auto &columns = session.configuration.columns;
    const bool hasRows = table.RowCount() != 0;

    // Row selection: flags replace the configuration's expression.
    if (!filter.Active())
    {
        session.expression = session.configuration.view.expression;
    }
    else if (filter.OnlyInvert())
    {
        session.expression =
            loglib::FilterExpression{loglib::FilterExpression::Not{session.configuration.view.expression}};
    }
    else
    {
        auto built = BuildRowFilter(filter, table, runtime, command);
        if (!built)
        {
            return std::unexpected(std::move(built.error()));
        }
        session.expression = std::move(*built);
    }

    // Sort: `--sort` replaces the configuration's sort.
    if (view.sort)
    {
        auto parsed = ParseSortFlag(*view.sort, columns, command);
        if (parsed)
        {
            session.sort = *parsed;
        }
        else if (hasRows)
        {
            return std::unexpected(std::move(parsed.error()));
        }
    }
    else if (const auto persistedColumn = loglib::FindColumnByKeys(session.configuration.view.sort.columnKeys, columns))
    {
        const auto &persisted = session.configuration.view.sort;
        session.sort = SortChoice{.columnIndex = *persistedColumn, .direction = persisted.direction};
    }

    // Columns: `--all-columns` beats `--columns` beats the configuration.
    std::vector<std::size_t> order; // new position -> table index; empty keeps the table order.
    if (view.allColumns)
    {
        for (loglib::Column &column : columns)
        {
            column.visible = true;
        }
        session.visibleColumns.resize(columns.size());
        for (std::size_t i = 0; i < columns.size(); ++i)
        {
            session.visibleColumns[i] = i;
        }
    }
    else if (view.columns)
    {
        auto selected = ParseColumnsFlag(*view.columns, columns, command, !hasRows);
        if (!selected)
        {
            return std::unexpected(std::move(selected.error()));
        }
        session.visibleColumns = *selected;
        std::vector<bool> taken(columns.size(), false);
        std::vector<std::size_t> unique;
        for (const std::size_t index : *selected)
        {
            if (!taken[index])
            {
                taken[index] = true;
                unique.push_back(index);
            }
        }
        order = unique;
        for (std::size_t i = 0; i < columns.size(); ++i)
        {
            if (!taken[i])
            {
                order.push_back(i);
            }
        }
        std::vector<loglib::Column> reordered;
        reordered.reserve(columns.size());
        for (std::size_t position = 0; position < order.size(); ++position)
        {
            loglib::Column column = std::move(columns[order[position]]);
            column.visible = position < unique.size();
            reordered.push_back(std::move(column));
        }
        columns = std::move(reordered);
    }
    else
    {
        session.visibleColumns = loglib::VisibleColumnIndices(columns);
    }

    // The sort names its column by keys, so the written column order does not matter.
    session.configuration.view.expression = session.expression;
    session.configuration.view.sort = loglib::Sort{};
    if (session.sort)
    {
        session.configuration.view.sort.columnKeys = table.Layout().Columns()[session.sort->columnIndex].keys;
        session.configuration.view.sort.direction = session.sort->direction;
    }
    return session;
}

std::optional<Failure> CheckSaveTargets(
    const SaveTargets &targets,
    const InputOptions &input,
    const GlobalOptions &global,
    bool force,
    std::string_view command
)
{
    const auto check = [&](const std::optional<std::filesystem::path> &target,
                           std::string_view flag) -> std::optional<Failure> {
        if (!target)
        {
            return std::nullopt;
        }
        if (IsDeviceOrPipe(*target))
        {
            return MakeFailure(
                ExitCode::Output,
                command,
                std::format("'{}' names '{}', which is a pipe or a device and not a file.", flag, target->string())
            );
        }
        std::error_code ec;
        if (!std::filesystem::exists(*target, ec))
        {
            return std::nullopt;
        }
        const bool isSource = std::ranges::any_of(LoadedFiles(input, global), [&](const std::filesystem::path &file) {
            return std::filesystem::equivalent(file, *target, ec);
        });
        if (isSource)
        {
            return SessionFail(
                command, std::format("'{}' names the source '{}', which it would replace.", flag, target->string())
            );
        }
        if (!force)
        {
            return MakeFailure(
                ExitCode::Output,
                command,
                std::format("'{}' file '{}' already exists; pass --force to overwrite.", flag, target->string())
            );
        }
        return std::nullopt;
    };
    if (auto failure = check(targets.session, "--save-session"))
    {
        return failure;
    }
    return check(targets.columns, "--save-columns");
}

std::optional<Failure> SaveSessionFiles(
    const SaveTargets &targets,
    const InputOptions &input,
    const GlobalOptions &global,
    const LoadedTable &loaded,
    const EffectiveSession &session
)
{
    if (targets.session)
    {
        loglib::LogConfiguration configuration = session.configuration;
        configuration.source = BuildSavedSource(input, global, loaded);
        if (auto failure = WriteOne(configuration, *targets.session, loglib::SaveScope::Full))
        {
            return failure;
        }
    }
    if (targets.columns)
    {
        if (auto failure = WriteOne(session.configuration, *targets.columns, loglib::SaveScope::Columns))
        {
            return failure;
        }
    }
    return std::nullopt;
}

} // namespace slp
