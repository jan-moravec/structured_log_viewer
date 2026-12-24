// Benchmarks of loading a file whose time column is detected by its name, with no configuration. They measure who
// converts the time text and what it costs: the table sink that reports detected columns back to the parser, a sink
// that does not (the desktop application), and a table that has its time columns before the parse starts. The same file
// goes through each path, so the differences are the cost of the conversion. A further file has two time keys. Every
// result is checked outside the timed part.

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
    OneKey,
    TwoKeys,
};

[[nodiscard]] std::vector<std::string> TimeKeysOf(Shape shape)
{
    if (shape == Shape::TwoKeys)
    {
        return {"timestamp", "created_at"};
    }
    return {"timestamp"};
}

/**
 * JSON lines with an offset appended to the time of each record, and with a second time key when the shape has one. The
 * generator writes the time as text without an offset, under the key timestamp.
 */
test_common::LogFormat ShapedFormat(Shape shape)
{
    const test_common::LogFormat base = test_common::JsonLines();
    return test_common::LogFormat{
        .suggestedExtension = ".log",
        .writeHeader = base.writeHeader,
        .writeLine = [base, shape](const test_common::LogRecord &original) {
            test_common::LogRecord record = original;
            const std::string text = record["timestamp"].get_string();
            record.get_object().erase("timestamp");
            record["timestamp"] = text + "+02:00";
            if (shape == Shape::TwoKeys)
            {
                record["created_at"] = text + "-05:30";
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

/** Checks the table of the last load: the row count, the time columns, and that each row holds a time in them. */
[[nodiscard]] std::string CheckLoad(const PathLoad &load, std::size_t rows, const std::vector<std::string> &keys)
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
        if (table.Layout().Columns()[found].type != ColumnType::Time)
        {
            return "column " + key + " is not a Time column";
        }
        for (std::size_t row = 0; row < rows; ++row)
        {
            if (!std::holds_alternative<TimeStamp>(table.ValueAt(row, found)))
            {
                return "row " + std::to_string(row) + " of " + key + " does not hold a time";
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
        return !tier.suffix.empty() || threads == 1 ? 1 : MEDIUM_LARGE_ITERATIONS;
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
                [variant, keys = TimeKeysOf(variant.shape), format = JsonSpec()](GeneratedLogFile &file) {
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
                    const std::string problem = CheckLoad(load, file.RecordCount(), TimeKeysOf(shape));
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

[[nodiscard]] std::string Title(const std::string &what, const std::string &path)
{
    return "Time conversion: JSON " + CountText(FULL_TIER.rows) + ", " + what + path;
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
            .shape = Shape::OneKey,
            .path = TimePath::TableSink,
            .tier = SMOKE_TIER,
        },
        files
    );

    // The three paths over the same JSON file, then the table sink on one thread and on a file with two time keys.
    RegisterVariant(Variant{.name = Title("", TABLE_SINK), .shape = Shape::OneKey, .path = TimePath::TableSink}, files);
    RegisterVariant(
        Variant{.name = Title("", NO_FEEDBACK), .shape = Shape::OneKey, .path = TimePath::NoFeedback}, files
    );
    RegisterVariant(Variant{.name = Title("", UP_FRONT), .shape = Shape::OneKey, .path = TimePath::UpFront}, files);
    RegisterVariant(
        Variant{
            .name = Title("", TABLE_SINK) + ", 1 thread",
            .shape = Shape::OneKey,
            .path = TimePath::TableSink,
            .threads = 1,
        },
        files
    );
    RegisterVariant(
        Variant{.name = Title("two time keys, ", TABLE_SINK), .shape = Shape::TwoKeys, .path = TimePath::TableSink},
        files
    );
}

} // namespace bench
