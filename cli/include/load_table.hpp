#pragma once

#include "commands.hpp"
#include "diagnostics.hpp"
#include "options.hpp"

#include <jspdlog/jspdlog.h>

#include <loglib/config/format_spec.hpp>
#include <loglib/config/session_view.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stop_token.hpp>
#include <loglib/parse/format_detection.hpp>
#include <loglib/parse/parser_options.hpp>
#include <loglib/parse/regex_template_catalog.hpp>
#include <loglib/table/log_table.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slp
{

class Console;

/**
 * @brief Result of loading every positional source into one table.
 *
 * `format` is the first source's resolved format. `linesConsumed` is the
 * number of physical lines read from all sources.
 */
struct LoadedTable
{
    loglib::LogTable table;
    /** @brief The view that `--config` or a bundle seeded. It is the default when neither did. */
    loglib::SessionView view;
    std::vector<loglib::ParseError> parseErrors;
    /** @brief How many parse errors all sources had. A source stores only its first ones in parseErrors. */
    std::uint64_t parseErrorCount = 0;
    std::optional<loglib::FormatSpec> format;
    std::uint64_t linesConsumed = 0;
};

/**
 * @brief Says why data cannot be parsed as text, from its first bytes, or returns nothing when it can.
 *
 * It finds compressed data that was not decompressed, as standard input and a followed file can hold, and UTF-16 text,
 * as Windows PowerShell writes it. Both would otherwise load as garbage.
 */
[[nodiscard]] std::optional<std::string> UnreadableDataReason(std::string_view head);

/** @brief Why a device or a pipe is refused as a source, and what to do instead. */
inline constexpr std::string_view DEVICE_OR_PIPE_REASON =
    "is a pipe or a device and not a file; pipe the data into slp and name the source -";

/** @brief Lower-case name of @p format, as `--format` spells it. */
[[nodiscard]] std::string_view FormatName(loglib::LogFormat format) noexcept;

/**
 * @brief Loads and parses `input.sources` into one table, in the order given.
 *
 * A bundle's embedded configuration seeds the table before the first
 * `AddSource`. `input.config` seeds it the same way and replaces the
 * bundle's, minus its `source`. Warnings go to @p console as they occur.
 *
 * @param global Global flags.
 * @param input Sources and parser flags.
 * @param console Diagnostic output.
 * @param runtime Process context.
 * @return The loaded table, or the failure that stopped loading.
 */
[[nodiscard]] std::expected<LoadedTable, Failure> LoadTable(
    const GlobalOptions &global, const InputOptions &input, const Console &console, const RuntimeContext &runtime
);

/**
 * @brief Builds the regex template catalog for a run: the built-in templates plus the ones the user saved.
 *
 * Reads `global.templateDir` or the library's user template directory.
 * Unreadable template files become warnings on @p console.
 */
[[nodiscard]] loglib::RegexTemplateCatalog LoadUserTemplates(const GlobalOptions &global, const Console &console);

/**
 * @brief The format of a live byte stream.
 *
 * A pinned `--format` gives that format. Without one the result is empty,
 * which means the format is detected from the first bytes the producer
 * delivers.
 *
 * @return The format or nothing, or a usage failure when the regex pattern cannot be resolved.
 */
[[nodiscard]] std::expected<std::optional<loglib::FormatSpec>, Failure> StreamFormat(
    const GlobalOptions &global, const InputOptions &input, const loglib::RegexTemplateCatalog &catalog
);

/**
 * @brief Parser options shared by every command that parses.
 *
 * The time columns and the default source zone come from @p table, so the parser converts the table's Time columns.
 *
 * @param global Global flags that supply `--threads`.
 * @param input Parser flags.
 * @param table The table the parser will fill.
 * @param stop Token the parser polls between batches.
 */
[[nodiscard]] loglib::ParserOptions MakeParserOptions(
    const GlobalOptions &global,
    const InputOptions &input,
    const loglib::LogTable &table,
    const loglib::StopToken &stop,
    const jspdlog::json_logger &logger
);

} // namespace slp
