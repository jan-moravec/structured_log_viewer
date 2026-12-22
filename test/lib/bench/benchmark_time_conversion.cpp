// Benchmarks of loading a file whose time column is detected by its name, with no configuration. They measure who
// converts the time text and what it costs: the table sink that reports detected columns back to the parser, a sink
// that does not (the desktop application), and a table that has its time columns before the parse starts. The same file
// goes through each path, so the differences are the cost of the conversion. Further files change the format, the text
// of the time, the values of the time key and the number of time keys. Every result is checked outside the timed part.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/time_conversion_paths.hpp>
#include <loglib_test/time_zones.hpp>
#include <test_common/log_record.hpp>

#include <loglib/core/file_line_source.hpp>
#include <loglib/parse/parse.hpp>

#include <test_common/log_format.hpp>

#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace bench
{

namespace
{

/** What the time keys of the generated file hold. */
enum class Shape : std::uint8_t
{
    JsonOffset,
    JsonNaive,
    JsonInteger,
    JsonTwoKeys,
    LogfmtOffset,
};

[[nodiscard]] std::vector<std::string> TimeKeysOf(Shape shape)
{
    switch (shape)
    {
    case Shape::JsonOffset:
    case Shape::JsonNaive:
        return {"timestamp"};
    case Shape::JsonInteger:
        return {"time"};
    case Shape::JsonTwoKeys:
        return {"timestamp", "created_at"};
    case Shape::LogfmtOffset:
        return {"ts"};
    }
    return {};
}

/**
 * The generator's format with the time of each record rewritten as the shape says. The generator writes the time as
 * text without an offset, under the key timestamp.
 */
test_common::LogFormat ShapedFormat(Shape shape)
{
    const test_common::LogFormat base = shape == Shape::LogfmtOffset ? test_common::Logfmt() : test_common::JsonLines();
    const auto row = std::make_shared<std::int64_t>(0);
    return test_common::LogFormat{
        .suggestedExtension = ".log",
        .writeHeader = base.writeHeader,
        .writeLine = [base, shape, row](const test_common::LogRecord &original) {
            test_common::LogRecord record = original;
            const std::string text = record["timestamp"].get_string();
            record.get_object().erase("timestamp");
            const std::int64_t index = (*row)++;
            switch (shape)
            {
            case Shape::JsonOffset:
                record["timestamp"] = text + "+02:00";
                break;
            case Shape::JsonNaive:
                record["timestamp"] = text;
                break;
            case Shape::JsonInteger:
                record["time"] = index;
                break;
            case Shape::JsonTwoKeys:
                record["timestamp"] = text + "+02:00";
                record["created_at"] = text + "-05:30";
                break;
            case Shape::LogfmtOffset:
                record["ts"] = text + "+02:00";
                break;
            }
            return base.writeLine(record);
        },
    };
}

/** The file of a shape and a size. Equal arguments give one file, so it is generated once. */
[[nodiscard]] SharedLogFile FileFor(
    std::map<std::pair<Shape, std::size_t>, SharedLogFile> &files, Shape shape, std::size_t rows
)
{
    SharedLogFile &file = files[{shape, rows}];
    if (!file)
    {
        file = MakeLazy<GeneratedLogFile>([shape, rows] {
            InitializeTimezoneData();
            return MakeLogFile(rows, ShapedFormat(shape));
        });
    }
    return file;
}

/**
 * Checks the table of the last load: the row count, the time columns, and what each row holds in them. A key whose
 * values are integers must keep them as numbers.
 */
[[nodiscard]] std::string CheckLoad(
    const PathLoad &load, std::size_t rows, const std::vector<std::string> &keys, bool numbers
)
{
    if (!load.table || load.table->RowCount() != rows)
    {
        return "loaded the wrong number of rows";
    }
    if (!load.errors.empty())
    {
        return "the load reported errors";
    }
    const LogTable &table = *load.table;
    for (const std::string &key : keys)
    {
        std::size_t found = table.ColumnCount();
        for (std::size_t column = 0; column < table.ColumnCount(); ++column)
        {
            if (table.ColumnHeader(column) == key)
            {
                found = column;
                break;
            }
        }
        if (found == table.ColumnCount())
        {
            return "no column " + key;
        }
        if (!numbers && table.Layout().Columns()[found].type != ColumnType::Time)
        {
            return "column " + key + " is not a Time column";
        }
        for (std::size_t row = 0; row < rows; ++row)
        {
            const LogValue value = table.ValueAt(row, found);
            const bool isTime = std::holds_alternative<TimeStamp>(value);
            const bool isNumber = std::holds_alternative<std::int64_t>(value) ||
                                  std::holds_alternative<std::uint64_t>(value) || std::holds_alternative<double>(value);
            if (numbers ? !isNumber : !isTime)
            {
                return "row " + std::to_string(row) + " of " + key + " holds the wrong kind of value";
            }
        }
    }
    return {};
}

struct Variant
{
    std::string name;
    Shape shape;
    TimePath path;
    unsigned threads = 0;
    Tier tier = FULL_TIER;

    /** One thread is slow enough to time once. The others take about 150 ms, so a few iterations average out noise. */
    [[nodiscard]] int Iterations() const
    {
        return tier.smoke || threads == 1 ? 1 : MEDIUM_LARGE_ITERATIONS;
    }
};

void RegisterVariant(const Variant &variant, std::map<std::pair<Shape, std::size_t>, SharedLogFile> &files)
{
    RegisterLarge(
        variant.name,
        variant.tier,
        LargeBenchmark<GeneratedLogFile, PathLoad>{
            .input = FileFor(files, variant.shape, variant.tier.rows),
            // The run returns the table, so the next run destroys it inside the timed part.
            .run =
                [variant,
                 keys = TimeKeysOf(variant.shape),
                 format = variant.shape == Shape::LogfmtOffset ? LogfmtSpec() : JsonSpec()](GeneratedLogFile &file) {
                    return LoadFileViaPath(
                        variant.path,
                        format,
                        std::make_unique<FileLineSource>(file.Path()),
                        variant.threads,
                        /*batchBytes=*/0,
                        keys
                    );
                },
            .report =
                [shape = variant.shape](benchmark::State &state, GeneratedLogFile &file, const PathLoad &load) {
                    const std::string problem =
                        CheckLoad(load, file.RecordCount(), TimeKeysOf(shape), shape == Shape::JsonInteger);
                    if (!problem.empty())
                    {
                        Fail(state, problem);
                        return;
                    }
                    SetThroughput(state, file.RecordCount(), std::filesystem::file_size(file.Path()));
                },
            .iterations = variant.Iterations(),
        }
    );
}

[[nodiscard]] std::string Title(const std::string &format, const std::string &what, const std::string &path)
{
    return "Time conversion: " + format + " " + CountText(FULL_TIER.rows) + ", " + what + path;
}

} // namespace

void RegisterTimeConversionBenchmarks()
{
    constexpr const char *TABLE_SINK = "table sink, no configuration";
    constexpr const char *NO_FEEDBACK = "sink without feedback, no configuration";
    constexpr const char *UP_FRONT = "columns given up front";

    std::map<std::pair<Shape, std::size_t>, SharedLogFile> files;

    // Smoke: the table sink path at the smoke size.
    RegisterVariant(
        Variant{
            .name = "Time conversion: JSON " + CountText(SMOKE_TIER.rows) + ", " + TABLE_SINK,
            .shape = Shape::JsonOffset,
            .path = TimePath::TableSink,
            .tier = SMOKE_TIER,
        },
        files
    );

    // The three paths over the same JSON file, then the same at one and eight threads.
    RegisterVariant(
        Variant{.name = Title("JSON", "", TABLE_SINK), .shape = Shape::JsonOffset, .path = TimePath::TableSink}, files
    );
    RegisterVariant(
        Variant{.name = Title("JSON", "", NO_FEEDBACK), .shape = Shape::JsonOffset, .path = TimePath::NoFeedback}, files
    );
    RegisterVariant(
        Variant{.name = Title("JSON", "", UP_FRONT), .shape = Shape::JsonOffset, .path = TimePath::UpFront}, files
    );
    for (const unsigned threads : {1U, 8U})
    {
        const std::string suffix = ", " + std::to_string(threads) + (threads == 1 ? " thread" : " threads");
        RegisterVariant(
            Variant{
                .name = Title("JSON", "", TABLE_SINK) + suffix,
                .shape = Shape::JsonOffset,
                .path = TimePath::TableSink,
                .threads = threads,
            },
            files
        );
        RegisterVariant(
            Variant{
                .name = Title("JSON", "", NO_FEEDBACK) + suffix,
                .shape = Shape::JsonOffset,
                .path = TimePath::NoFeedback,
                .threads = threads,
            },
            files
        );
        RegisterVariant(
            Variant{
                .name = Title("JSON", "", UP_FRONT) + suffix,
                .shape = Shape::JsonOffset,
                .path = TimePath::UpFront,
                .threads = threads,
            },
            files
        );
    }

    RegisterVariant(
        Variant{.name = Title("logfmt", "", TABLE_SINK), .shape = Shape::LogfmtOffset, .path = TimePath::TableSink},
        files
    );
    RegisterVariant(
        Variant{
            .name = Title("JSON", "naive time text, ", TABLE_SINK),
            .shape = Shape::JsonNaive,
            .path = TimePath::TableSink,
        },
        files
    );
    RegisterVariant(
        Variant{
            .name = Title("JSON", "integer time values, ", TABLE_SINK),
            .shape = Shape::JsonInteger,
            .path = TimePath::TableSink,
        },
        files
    );
    RegisterVariant(
        Variant{
            .name = Title("JSON", "two time keys, ", TABLE_SINK),
            .shape = Shape::JsonTwoKeys,
            .path = TimePath::TableSink,
        },
        files
    );
}

} // namespace bench
