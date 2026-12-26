#pragma once

#include "commands.hpp"
#include "diagnostics.hpp"
#include "load_table.hpp"
#include "options.hpp"

#include <loglib/config/log_configuration.hpp>
#include <loglib/query/row_ordering.hpp>
#include <loglib/table/log_table.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace slp
{

/** @brief Sort column and direction after precedence resolution. */
struct SortChoice
{
    std::size_t columnIndex = 0;
    loglib::SortDirection direction = loglib::SortDirection::Ascending;
};

/**
 * @brief Session state after bundle, `--config`, and flags are merged.
 *
 * `expression` and `sort` drive row selection. `visibleColumns` lists
 * table column indices in display order. `configuration` is the
 * effective post-flag configuration written by the save flags; its
 * `source` is empty until `SaveSessionFiles` fills it.
 */
struct EffectiveSession
{
    loglib::FilterExpression expression;
    std::optional<SortChoice> sort;
    std::vector<std::size_t> visibleColumns;
    loglib::LogConfiguration configuration;
};

/**
 * @brief Reads a session or columns file for `--config`.
 *
 * The embedded `source` is discarded so the file never rebinds the
 * sources named on the command line.
 *
 * @param path Configuration file.
 * @return The configuration, or a one-sentence reason.
 */
[[nodiscard]] std::expected<loglib::LogConfiguration, std::string> LoadConfigFile(const std::filesystem::path &path);

/**
 * @brief Rejects a filter that names an unknown column or holds an invalid pattern.
 *
 * Without this check, a condition on an unknown column would be dropped and its filter would let every row through. A
 * live source may still gain the column, so slp tail holds its rows back while this returns a failure. A table with no
 * rows has no columns to check.
 *
 * @param filter Row-selection flags.
 * @param session Effective session holding the built expression.
 * @param table Loaded table.
 * @param command Command name for the message.
 * @return The failure to report, or `std::nullopt` when the filter is sound.
 */
[[nodiscard]] std::optional<Failure> CheckLoadedFilter(
    const FilterOptions &filter,
    const EffectiveSession &session,
    const loglib::LogTable &table,
    std::string_view command
);

/**
 * @brief Resolves the effective session for a loaded table.
 *
 * Precedence, lowest to highest:
 *  1. The configuration embedded in a bundle, seeded by LoadTable.
 *  2. The --config file, which LoadTable seeds in place of the bundle's.
 *  3. Individual flags: --filter, --since, --until, --min-level, --invert, --sort, --columns, and --all-columns.
 *
 * This step starts from the table's columns and the seeded view. Any row flag replaces the configuration's expression;
 * --invert alone negates it. --sort replaces the configuration's sort. --all-columns or --columns replaces column
 * visibility, and --columns also moves the listed columns first in the written configuration.
 *
 * A flag that names an unknown column is a failure, except when the table has no rows: an empty log has no columns yet,
 * and a script that runs on it should see an empty result and not a usage error.
 *
 * @param filter Row flags.
 * @param view Sort and column flags.
 * @param seed The view that layers 1 and 2 produced, as LoadedTable::view holds it.
 * @param table Loaded table whose columns hold layers 1 and 2.
 * @param runtime Process context for time zone resolution.
 * @param command Subcommand name for error lines.
 * @return The merged session, or a usage failure.
 */
[[nodiscard]] std::expected<EffectiveSession, Failure> ApplySessionConfiguration(
    const FilterOptions &filter,
    const ViewOptions &view,
    const loglib::SessionView &seed,
    const loglib::LogTable &table,
    const RuntimeContext &runtime,
    std::string_view command
);

/**
 * @brief Refuses save files that would destroy something, before any source is loaded.
 *
 * A save file that is also a source is always refused, because it would replace the log. The rotated siblings that load
 * with a source count as sources. A device or a pipe is refused too, because a file would take its place. Another
 * existing file is only replaced with --force, as the output file of slp query is.
 *
 * @param command Subcommand name for the message.
 * @return A usage failure for a source, an output failure for a device or an existing file, or nothing.
 */
[[nodiscard]] std::optional<Failure> CheckSaveTargets(
    const SaveTargets &targets,
    const InputOptions &input,
    const GlobalOptions &global,
    bool force,
    std::string_view command
);

/**
 * @brief Writes `--save-session` and `--save-columns` when requested.
 *
 * The session file gets `SaveScope::Full` with `source` set to the
 * user-facing locators from `input.sources`: the primary path, not
 * rotated siblings, and the compressed file, not its decompressed
 * copy. Standard input is omitted. When no locator remains the
 * `source` is empty. The columns file gets `SaveScope::Columns`.
 *
 * @param targets Files to write.
 * @param input Sources the user named.
 * @param global Global flags that supply `--no-rotation-history`.
 * @param loaded Load result that supplies the detected format.
 * @param session Effective session to persist.
 * @return `std::nullopt` on success, or an output failure (exit 5)
 * naming the file that could not be written.
 */
[[nodiscard]] std::optional<Failure> SaveSessionFiles(
    const SaveTargets &targets,
    const InputOptions &input,
    const GlobalOptions &global,
    const LoadedTable &loaded,
    const EffectiveSession &session
);

} // namespace slp
