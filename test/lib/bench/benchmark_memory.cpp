// Memory-per-row benchmark. It loads generated rows and reports where the bytes of the loaded table sit, split by the
// type that owns them, and the total per row. The figures are deterministic, so a change in the layout of a row shows
// up as a change in a counter. The unit test in test_row_memory.cpp limits the total for JSON rows. See CONTRIBUTING.md
// ## Benchmarking.
//
// The same walk runs on JSON, logfmt and Apache combined rows loaded from files, and on JSON rows that came through a
// live stream. A second benchmark times the destruction of a loaded table.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/producers.hpp>
#include <loglib_test/row_memory.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/file_loading.hpp>
#include <loglib/parse/parse.hpp>
#include <loglib/table/log_table.hpp>

#include <benchmark/benchmark.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

using namespace loglib_test;

namespace bench
{

namespace
{

/**
 * A loaded table of any kind, with the objects it reads from. The file and the table live together, because the rows
 * point into them.
 */
struct MemoryInput
{
    SharedLogFile file;
    std::unique_ptr<loglib::LoadResult> loaded;
    std::unique_ptr<loglib::LogTable> streamed;

    [[nodiscard]] const loglib::LogTable &Table() const
    {
        return streamed ? *streamed : loaded->table;
    }
};

std::unique_ptr<MemoryInput> LoadFileInput(SharedLogFile file)
{
    auto input = std::make_unique<MemoryInput>();
    input->file = std::move(file);
    const GeneratedLogFile &logFile = input->file->Get();
    InitializeTimezoneData();
    input->loaded = std::make_unique<loglib::LoadResult>(loglib::LoadFile(logFile.Path()));
    if (!input->loaded->errors.empty() || input->loaded->table.RowCount() != logFile.RecordCount())
    {
        throw std::runtime_error("the generated file did not load");
    }
    return input;
}

/** The JSON bytes of a file, fed to a stream source through the parser the way a live tail does. */
std::unique_ptr<MemoryInput> LoadStreamInput(SharedLogFile file)
{
    auto input = std::make_unique<MemoryInput>();
    input->file = std::move(file);
    const GeneratedLogFile &logFile = input->file->Get();
    std::ifstream in(logFile.Path(), std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    input->streamed = std::make_unique<loglib::LogTable>();
    auto producer = std::make_unique<InMemoryBytesProducer>(std::move(bytes));
    auto source = std::make_unique<loglib::StreamLineSource>(std::filesystem::path("memory_stream"));
    loglib::StreamLineSource *parseSource = source.get();
    input->streamed->AddSource(std::move(source));
    StreamSink sink;
    sink.table = input->streamed.get();
    ParseStream(*producer, *parseSource, JsonSpec(), sink);
    if (input->streamed->RowCount() != logFile.RecordCount())
    {
        throw std::runtime_error("the generated stream did not load");
    }
    return input;
}

/** The load happens once, outside the timed part. The timed part is the walk that adds up the memory of the rows. */
void RegisterMemoryOf(
    const std::string &name, std::function<std::unique_ptr<MemoryInput>()> make, std::size_t rows, const Tier &tier
)
{
    RegisterLarge(
        name,
        tier,
        LargeBenchmark<MemoryInput, RowMemory>{
            .input = MakeLazy<MemoryInput>(std::move(make)),
            .run =
                [](MemoryInput &input) {
                    RowMemory memory = MeasureRowMemory(input.Table());
                    benchmark::DoNotOptimize(memory);
                    return memory;
                },
            .report =
                [rows](benchmark::State &state, MemoryInput & /*input*/, const RowMemory &memory) {
                    if (memory.rows != rows || memory.Total() == 0)
                    {
                        Fail(state, "the table has the wrong number of rows");
                        return;
                    }
                    state.counters["line_objects_bytes"] = static_cast<double>(memory.lineObjects);
                    state.counters["owned_by_rows_bytes"] = static_cast<double>(memory.ownedByRows);
                    state.counters["field_arenas_bytes"] = static_cast<double>(memory.fieldArenas);
                    state.counters["line_offsets_bytes"] = static_cast<double>(memory.lineOffsets);
                    state.counters["arena_bytes"] = static_cast<double>(memory.arena);
                    state.counters["key_index_bytes"] = static_cast<double>(memory.keyIndex);
                    state.counters["enum_dictionaries_bytes"] = static_cast<double>(memory.enumDictionaries);
                    state.counters["total_bytes"] = static_cast<double>(memory.Total());
                    state.counters["bytes_per_row"] = memory.BytesPerRow();
                },
            .iterations = FAST_LARGE_ITERATIONS,
        }
    );
}

} // namespace

void RegisterMemoryBenchmarks()
{
    for (const Tier &tier : BOTH_TIERS)
    {
        const std::size_t rows = tier.rows;
        const SharedLogFile json = LargeLogFile(LogFileFormat::Json, rows);
        const SharedLogFile logfmt = LargeLogFile(LogFileFormat::Logfmt, rows);
        const SharedLogFile combined = LargeLogFile(LogFileFormat::ApacheCombined, rows);
        RegisterMemoryOf(
            "Memory per row of " + CountText(rows) + " loaded JSON rows",
            [json] { return LoadFileInput(json); },
            rows,
            tier
        );
        RegisterMemoryOf(
            "Memory per row of " + CountText(rows) + " loaded logfmt rows",
            [logfmt] { return LoadFileInput(logfmt); },
            rows,
            tier
        );
        RegisterMemoryOf(
            "Memory per row of " + CountText(rows) + " loaded Apache combined rows",
            [combined] { return LoadFileInput(combined); },
            rows,
            tier
        );
        RegisterMemoryOf(
            "Memory per row of " + CountText(rows) + " streamed JSON rows",
            [json] { return LoadStreamInput(json); },
            rows,
            tier
        );
    }

    // The time to destroy a loaded table, which frees every row and unmaps the file. Loading is not timed. The file is
    // not shared, because unmapping takes longer for a file that was written long before.
    RegisterLarge(
        "Table teardown of 1'000'000 loaded JSON rows",
        FULL_TIER,
        LargeBenchmark<GeneratedLogFile, double>{
            .input = MakeLazy<GeneratedLogFile>([] { return MakeLogFile(FULL_TIER.rows, test_common::JsonLines()); }),
            .run =
                [](GeneratedLogFile &file) {
                    InitializeTimezoneData();
                    auto loaded = std::make_unique<loglib::LoadResult>(loglib::LoadFile(file.Path()));
                    if (loaded->table.RowCount() != file.RecordCount())
                    {
                        throw std::runtime_error("the table has the wrong number of rows");
                    }
                    const auto start = std::chrono::steady_clock::now();
                    loaded.reset();
                    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                },
            .report = [](benchmark::State & /*state*/, GeneratedLogFile & /*file*/, const double & /*seconds*/) {},
            .seconds = [](const double &seconds) { return seconds; },
            .iterations = FAST_LARGE_ITERATIONS,
            .warmUpRuns = 0,
        }
    );
}

} // namespace bench
