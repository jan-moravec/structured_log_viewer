#include "cli_filter.hpp"

#include "text_util.hpp"

#include <loglib/config/column.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/query_parser.hpp>
#include <loglib/time/time_input.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace slp
{

namespace
{

[[nodiscard]] Failure FilterFail(std::string_view command, std::string_view sentence)
{
    return MakeFailure(ExitCode::Usage, command, sentence);
}

[[nodiscard]] Failure FilterSyntaxFailure(std::string_view query, const loglib::ValidationError &error)
{
    Failure failure{
        .code = ExitCode::Usage,
        .text = FormatFilterParseDiagnostic(query, error.offset.value_or(0), error.message),
    };
    failure.text.push_back('\n');
    return failure;
}

/** The failure for a time that --since or --until cannot read. */
[[nodiscard]] Failure TimeFailure(std::string_view command, std::string_view flag, std::string_view text)
{
    return FilterFail(
        command,
        std::format(
            "'{}' could not parse the time '{}'. Use a date, an ISO time such as 2024-05-01T14:00:00Z, now, or a "
            "relative time such as -30m or -2h.",
            flag,
            text
        )
    );
}

} // namespace

std::string AvailableColumnList(const std::vector<loglib::Column> &columns)
{
    if (columns.empty())
    {
        return "(none)";
    }
    std::vector<std::string> headers;
    headers.reserve(columns.size());
    for (const loglib::Column &column : columns)
    {
        headers.push_back(column.header);
    }
    return JoinComma(headers);
}

int FindColumnByName(const std::vector<loglib::Column> &columns, std::string_view name)
{
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].header == name)
        {
            return static_cast<int>(i);
        }
    }
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (std::ranges::find(columns[i].keys, name) != columns[i].keys.end())
        {
            return static_cast<int>(i);
        }
    }
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        const bool match = EqualsIgnoreCase(columns[i].header, name) ||
                           std::ranges::any_of(columns[i].keys, [name](const std::string &key) {
                               return EqualsIgnoreCase(key, name);
                           });
        if (match)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int FirstColumnOfType(const std::vector<loglib::Column> &columns, loglib::ColumnType type)
{
    for (std::size_t i = 0; i < columns.size(); ++i)
    {
        if (columns[i].type == type)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int FindLevelColumn(const loglib::LogTable &table)
{
    const auto &columns = table.Layout().Columns();
    if (const int typed = FirstColumnOfType(columns, loglib::ColumnType::Level); typed >= 0)
    {
        return typed;
    }
    for (std::size_t column = 0; column < columns.size(); ++column)
    {
        if (!loglib::MayHoldLevels(columns[column]))
        {
            continue;
        }
        for (std::size_t row = 0; row < table.RowCount(); ++row)
        {
            if (LevelInRow(table, row, column) != loglib::LogLevel::Unknown)
            {
                return static_cast<int>(column);
            }
        }
    }
    return -1;
}

loglib::LogLevel LevelInRow(const loglib::LogTable &table, std::size_t row, std::size_t levelColumn)
{
    const loglib::Column &column = table.Layout().Columns()[levelColumn];
    if (column.type == loglib::ColumnType::Level)
    {
        return table.LevelAt(row, levelColumn).value_or(loglib::LogLevel::Unknown);
    }
    std::string buffer;
    return loglib::ResolveLevel(table.TextAt(row, levelColumn, buffer), column.levelMapping)
        .value_or(loglib::LogLevel::Unknown);
}

bool IsPresent(const loglib::LogValue &value) noexcept
{
    return !std::holds_alternative<std::monostate>(value);
}

std::optional<Failure> CheckFilterSyntax(
    const FilterOptions &filter, const loglib::TimeZoneContext &timeZone, std::string_view command
)
{
    for (const std::string &query : filter.filters)
    {
        const auto parsed = loglib::ParseQuery(query, timeZone);
        if (!parsed)
        {
            return FilterSyntaxFailure(query, parsed.error());
        }
        if (const auto problems = loglib::FindFilterPatternProblems(*parsed); !problems.empty())
        {
            return FilterFail(command, std::format("--filter: {}.", problems.front()));
        }
    }
    // Without a configuration every time column reads the default formats, so no column can make a bad time valid.
    const std::vector<std::string> formats = loglib::DefaultTimeParseFormats();
    const auto now = std::chrono::system_clock::now();
    if (filter.since && !loglib::ParseTimeInput(*filter.since, formats, now))
    {
        return TimeFailure(command, "--since", *filter.since);
    }
    if (filter.until && !loglib::ParseTimeInput(*filter.until, formats, now))
    {
        return TimeFailure(command, "--until", *filter.until);
    }
    return std::nullopt;
}

std::expected<loglib::FilterExpression, Failure> BuildRowFilter(
    const FilterOptions &filter, const loglib::LogTable &table, const RuntimeContext &runtime, std::string_view command
)
{
    const auto &columns = table.Layout().Columns();
    const bool hasRows = table.RowCount() != 0;
    loglib::FilterExpression::And combined;

    for (const std::string &query : filter.filters)
    {
        auto parsed = loglib::ParseQuery(query, runtime.timeZone);
        if (!parsed)
        {
            return std::unexpected(FilterSyntaxFailure(query, parsed.error()));
        }
        combined.children.push_back(std::move(*parsed));
    }

    if (filter.since || filter.until)
    {
        const int timeIndex = FirstColumnOfType(columns, loglib::ColumnType::Time);
        if (timeIndex < 0 && hasRows)
        {
            return std::unexpected(FilterFail(
                command,
                std::format(
                    "'--since' and '--until' need a time column; available columns are {}.",
                    AvailableColumnList(columns)
                )
            ));
        }
        const loglib::Column timeColumn =
            timeIndex < 0 ? loglib::Column{} : columns[static_cast<std::size_t>(timeIndex)];
        const auto now = std::chrono::system_clock::now();
        std::optional<std::int64_t> begin;
        std::optional<std::int64_t> end;
        auto parseBound = [&](std::string_view text, std::string_view flag) -> std::expected<std::int64_t, Failure> {
            const auto parsed = loglib::ParseTimeInput(text, timeColumn.parseFormats, now);
            if (!parsed)
            {
                return std::unexpected(TimeFailure(command, flag, text));
            }
            std::int64_t micros = parsed->microseconds;
            if (parsed->isNaive)
            {
                micros = runtime.timeZone.LocalToUtc(micros);
            }
            return micros;
        };
        if (filter.since)
        {
            auto value = parseBound(*filter.since, "--since");
            if (!value)
            {
                return std::unexpected(std::move(value.error()));
            }
            begin = *value;
        }
        if (filter.until)
        {
            auto value = parseBound(*filter.until, "--until");
            if (!value)
            {
                return std::unexpected(std::move(value.error()));
            }
            end = *value;
        }
        if (begin && end && *end < *begin)
        {
            return std::unexpected(FilterFail(command, "'--until' must not be earlier than '--since'."));
        }
        if (timeIndex >= 0)
        {
            loglib::FilterCondition rule{
                .columnKeys = timeColumn.keys,
                .test = loglib::TimeCondition{.begin = begin, .end = end},
            };
            combined.children.push_back(loglib::FilterExpression{loglib::FilterExpression::Leaf{std::move(rule)}});
        }
    }

    if (filter.minLevel && hasRows)
    {
        const int levelIndex = FindLevelColumn(table);
        if (levelIndex < 0)
        {
            return std::unexpected(FilterFail(
                command,
                std::format(
                    "'--min-level' needs a level column; available columns are {}.", AvailableColumnList(columns)
                )
            ));
        }
        // A condition that names levels matches every spelling of them, in a column of any type.
        loglib::EnumerationCondition selected;
        for (int value = static_cast<int>(*filter.minLevel); value <= static_cast<int>(loglib::LogLevel::Fatal);
             ++value)
        {
            selected.values.emplace_back(loglib::CanonicalLevelName(static_cast<loglib::LogLevel>(value)));
        }
        loglib::FilterCondition rule{
            .columnKeys = columns[static_cast<std::size_t>(levelIndex)].keys,
            .test = std::move(selected),
        };
        combined.children.push_back(loglib::FilterExpression{loglib::FilterExpression::Leaf{std::move(rule)}});
    }

    loglib::FilterExpression expression{std::move(combined)};
    if (filter.invert)
    {
        expression = loglib::FilterExpression{loglib::FilterExpression::Not{std::move(expression)}};
    }
    return expression;
}

} // namespace slp
