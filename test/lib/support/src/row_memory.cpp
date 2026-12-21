#include <loglib_test/row_memory.hpp>

#include <loglib_test/fixture_params.hpp>

#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/internal/memory_stats.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/stream_line_source.hpp>

#include <test_common/log_format.hpp>

#include <stdexcept>
#include <string>

namespace loglib_test
{

RowMemory MeasureRowMemory(const loglib::LogTable &table)
{
    RowMemory memory;
    const loglib::LogData &data = table.Data();
    memory.rows = data.Lines().size();
    memory.lineObjects = memory.rows * sizeof(loglib::LogLine);
    for (const loglib::LogLine &line : data.Lines())
    {
        memory.ownedByRows += loglib::internal::MemoryStats::RowOwnedBytes(line);
    }
    // The measured tables hold one source: a file or a stream.
    const loglib::LineSource *source = data.Sources().empty() ? nullptr : data.Sources().front().get();
    if (const auto *file = dynamic_cast<const loglib::FileLineSource *>(source); file != nullptr)
    {
        memory.fieldArenas = loglib::internal::MemoryStats::FieldArenasBytes(*file);
        memory.lineOffsets = loglib::internal::MemoryStats::LineOffsetsBytes(*file);
        memory.arena = loglib::internal::MemoryStats::OwnedStringsBytes(*file);
    }
    else if (const auto *stream = dynamic_cast<const loglib::StreamLineSource *>(source); stream != nullptr)
    {
        // A stream keeps the text of each line and its decoded strings.
        memory.arena = loglib::internal::MemoryStats::StreamOwnedBytes(*stream);
    }
    memory.keyIndex = loglib::internal::MemoryStats::KeyIndexBytes(data.Keys());
    memory.enumDictionaries = loglib::internal::MemoryStats::EnumDictionariesBytes(table.EnumDictionaries());
    return memory;
}

GeneratedJsonTable LoadGeneratedJsonTable(std::size_t rows, const std::string &fileName)
{
    GeneratedJsonTable result;
    result.file = std::make_unique<TestStructuredLogFile>(
        StreamedRecords{
            .count = rows,
            .seed = LARGE_FIXTURE_SEED,
            .timestamps = DeterministicBenchmarkTimestamps(),
        },
        test_common::JsonLines(),
        test_common::RecordSchema{},
        fileName
    );
    InitializeTimezoneData();
    result.loaded = std::make_unique<loglib::LoadResult>(loglib::LoadFile(result.file->GetFilePath()));
    if (!result.loaded->errors.empty() || result.loaded->table.RowCount() != rows)
    {
        throw std::runtime_error("the generated JSON file did not load");
    }
    return result;
}

} // namespace loglib_test
