#include <loglib_test/tables.hpp>

#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/internal/log_data_test_access.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/row_batch.hpp>

#include <algorithm>
#include <cassert>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace loglib_test
{

loglib::LogTable SingleColumnTable(
    const std::string &columnKey,
    loglib::ColumnType type,
    const std::vector<loglib::LogValue> &values,
    std::string printFormat
)
{
    auto source = IndexedMemorySource("");
    loglib::FileLineSource *sourcePtr = source.get();

    loglib::LogConfiguration configuration;
    configuration.columns.push_back({
        .header = columnKey,
        .keys = {columnKey},
        .printFormat = std::move(printFormat),
        .type = type,
        .parseFormats = {},
    });
    const loglib::ColumnLayout layout(configuration.columns);

    loglib::LogTable table(layout);
    table.AddSource(std::move(source));

    loglib::KeyIndex &keys = table.Keys();
    loglib::RowBatch batch;
    batch.firstLineNumber = 1;
    batch.lines.reserve(values.size());
    for (const loglib::LogValue &value : values)
    {
        batch.lines.push_back(MakeLine({{columnKey, value}}, keys, *sourcePtr));
    }
    if (!values.empty())
    {
        batch.newKeys.emplace_back(columnKey);
    }
    AppendFixtureBatch(table, std::move(batch));
    return table;
}

void AppendData(loglib::LogTable &table, loglib::LogData data)
{
    using namespace loglib;

    // The rows keep their sources, which are heap objects, so moving the pointers keeps every address.
    std::vector<std::unique_ptr<LineSource>> sources = internal::LogDataTestAccess::TakeSources(data);
    for (auto &source : sources)
    {
        table.AddSource(std::move(source));
    }

    // Map each key id of the data onto the table's key index.
    std::vector<KeyId> remap(data.Keys().Size());
    std::vector<std::string> newKeys;
    for (size_t id = 0; id < remap.size(); ++id)
    {
        const std::string_view key = data.Keys().KeyOf(static_cast<KeyId>(id));
        if (table.Keys().Find(key) == INVALID_KEY_ID)
        {
            newKeys.emplace_back(key);
        }
        remap[id] = table.Keys().GetOrInsert(key);
    }

    RowBatch batch;
    batch.lines.reserve(data.Lines().size());
    for (const LogLine &line : data.Lines())
    {
        std::vector<CompactLogValue> remapped;
        for (const auto &entry : line.CompactValues())
        {
            remapped.push_back(entry.WithKey(remap[entry.Key()]));
        }
        std::ranges::sort(remapped, [](const auto &a, const auto &b) { return a.Key() < b.Key(); });
        assert(line.Source() != nullptr);
        batch.lines.emplace_back(std::move(remapped), *line.Source(), line.LineId());
    }
    batch.newKeys = std::move(newKeys);
    (void)table.AppendBatch(std::move(batch));
}

loglib::LogTable TableFromData(loglib::LogData data, loglib::ColumnLayout configuration)
{
    loglib::LogTable table;
    table.SetLayout(std::move(configuration));
    AppendData(table, std::move(data));
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);
    return table;
}

} // namespace loglib_test
