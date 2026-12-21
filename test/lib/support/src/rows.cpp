#include <loglib_test/rows.hpp>

#include <loglib_test/common.hpp>
#include <loglib_test/table_fixture.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/row_batch.hpp>

#include <test_common/log_line_debug.hpp>

#include <utility>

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
    configuration.columns.push_back(
        {.header = columnKey,
         .keys = {columnKey},
         .printFormat = std::move(printFormat),
         .type = type,
         .parseFormats = {}}
    );
    const loglib::ColumnLayout layout(configuration.columns);

    loglib::LogTable table(layout);
    table.AddSource(std::move(source));

    loglib::KeyIndex &keys = table.Keys();
    loglib::RowBatch batch;
    batch.firstLineNumber = 1;
    batch.lines.reserve(values.size());
    for (const loglib::LogValue &value : values)
    {
        batch.lines.push_back(test_common::MakeLine({{columnKey, value}}, keys, *sourcePtr));
    }
    if (!values.empty())
    {
        batch.newKeys.emplace_back(columnKey);
    }
    AppendFixtureBatch(table, std::move(batch));
    return table;
}

} // namespace loglib_test
