// Definitions of the benchmark tables declared in table_inputs.hpp.

#include "table_inputs.hpp"

#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stream_line_source.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace bench
{

namespace
{

constexpr std::size_t BATCH_ROWS = 50'000;

/** One row in ten has this message, so the regex filters accept about 10 % of the rows. */
constexpr std::string_view TIMEOUT_PREFIX = "request failed: timeout after ";

Column MakeColumn(const std::string &name, ColumnType type, const std::string &printFormat)
{
    Column column;
    column.header = name;
    column.keys = {name};
    column.type = type;
    column.printFormat = printFormat;
    return column;
}

/**
 * A table of rows rows with a Time, a String, an Integer, a Floating and an Enumeration column. The Time column holds
 * shuffled values, so sorting it has work to do. With textColumns it also has a path column, whose cells share a long
 * prefix, and a spaced column, which holds the message with every space doubled in half of the rows.
 */
std::unique_ptr<MixedTable> BuildMixedTable(std::size_t rows, const char *fileName, bool textColumns = false)
{
    InitializeTimezoneData();
    auto result = std::make_unique<MixedTable>();
    result->rows = rows;

    LogConfiguration configuration;
    Column time = MakeColumn("time", ColumnType::Time, "%F %H:%M:%S");
    time.parseFormats = {"%FT%T"};
    configuration.columns.push_back(std::move(time));
    configuration.columns.push_back(MakeColumn("message", ColumnType::String, "{}"));
    configuration.columns.push_back(MakeColumn("count", ColumnType::Integer, "{}"));
    configuration.columns.push_back(MakeColumn("ratio", ColumnType::Floating, "{:.3f}"));
    configuration.columns.push_back(MakeColumn("region", ColumnType::Enumeration, "{}"));
    if (textColumns)
    {
        configuration.columns.push_back(MakeColumn("path", ColumnType::String, "{}"));
        configuration.columns.push_back(MakeColumn("spaced", ColumnType::String, "{}"));
    }

    // The layout sanitizes the print formats, as it does for the application.
    const ColumnLayout manager(configuration.columns);
    result->table = std::make_unique<LogTable>(manager);
    LogTable &table = *result->table;
    table.SetTimeSettings({.displayZone = TestTimeZone(), .sourceTime = {.zone = TestTimeZone()}});
    auto source = std::make_unique<FileLineSource>(result->directory.Write(std::string(fileName), ""));
    FileLineSource &sourceRef = *source;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    std::vector<std::string> names = {"time", "message", "count", "ratio", "region"};
    if (textColumns)
    {
        names.emplace_back("path");
        names.emplace_back("spaced");
    }
    std::vector<KeyId> ids;
    ids.reserve(names.size());
    for (const std::string &name : names)
    {
        ids.push_back(keys.GetOrInsert(name));
    }

    const std::vector<std::string> otherMessages = {
        "request handled for user",
        "cache miss on key",
        "background sweep complete",
        "auth token refresh ok",
        "shutdown signal received",
        "connection pool resized",
    };
    const std::vector<std::string> regions = {"north", "south", "east", "west"};
    const TimeStamp base{std::chrono::seconds{1767225600}};

    // NOLINTNEXTLINE(cert-msc32-c, cert-msc51-cpp, bugprone-random-generator-seed)
    std::mt19937 rng{0xC0FFEE3U};
    std::uniform_int_distribution<std::int64_t> timeOffset{0, std::int64_t{86'400} * 1'000'000};
    for (std::size_t first = 0; first < rows; first += BATCH_ROWS)
    {
        const std::size_t batchRows = std::min(BATCH_ROWS, rows - first);
        RowBatch batch;
        batch.firstLineNumber = first + 1;
        batch.lines.reserve(batchRows);
        for (std::size_t i = 0; i < batchRows; ++i)
        {
            const std::uint32_t pick = rng();
            std::string message;
            if (pick % 10 == 0)
            {
                message = std::string(TIMEOUT_PREFIX) + std::to_string(100 + (rng() % 900)) + " ms";
                ++result->timeoutRows;
            }
            else
            {
                message = otherMessages[(pick / 10) % otherMessages.size()] + " id=" + std::to_string(rng() % 100'000);
            }
            std::string spaced;
            if (textColumns)
            {
                // The doubled spaces come from the row's draw, so the random sequence stays the one of the table
                // without text columns.
                for (const char ch : message)
                {
                    spaced.push_back(ch);
                    if (ch == ' ' && (pick & 1U) != 0U)
                    {
                        spaced.push_back(' ');
                    }
                }
            }
            std::vector<std::pair<KeyId, LogValue>> values;
            values.reserve(names.size());
            values.emplace_back(ids[TIME_COLUMN], base + std::chrono::microseconds{timeOffset(rng)});
            values.emplace_back(ids[MESSAGE_COLUMN], std::move(message));
            values.emplace_back(ids[COUNT_COLUMN], static_cast<std::int64_t>(rng() % 1'000'000));
            values.emplace_back(ids[RATIO_COLUMN], static_cast<double>(rng() % 1'000'000) / 1000.0);
            values.emplace_back(ids[REGION_COLUMN], regions[rng() % regions.size()]);
            if (textColumns)
            {
                values.emplace_back(
                    ids[PATH_COLUMN],
                    "/var/log/application/services/ingest/workers/shard-" + std::to_string(pick % 100'000)
                );
                values.emplace_back(ids[SPACED_COLUMN], std::move(spaced));
            }
            // A row keeps its values sorted by key id, which the key index does not promise to hand out in order.
            std::ranges::sort(values, [](const auto &lhs, const auto &rhs) { return lhs.first < rhs.first; });
            batch.lines.emplace_back(std::move(values), sourceRef, 0);
        }
        if (first == 0)
        {
            for (const std::string &name : names)
            {
                batch.newKeys.emplace_back(name);
            }
        }
        AppendFixtureBatch(table, std::move(batch));
    }
    if (table.RowCount() != rows || result->timeoutRows == 0)
    {
        throw std::runtime_error("the mixed table was not built");
    }
    return result;
}

std::unique_ptr<MixedTable> BuildStreamTable(std::size_t rows)
{
    auto result = std::make_unique<MixedTable>();
    result->rows = rows;
    LogConfiguration configuration;
    configuration.columns.push_back(MakeColumn("message", ColumnType::String, "{}"));
    const ColumnLayout manager(configuration.columns);
    result->table = std::make_unique<LogTable>(manager);
    LogTable &table = *result->table;
    auto owned = std::make_unique<StreamLineSource>(std::filesystem::path("stream messages"));
    StreamLineSource &source = *owned;
    table.AddSource(std::move(owned));
    const KeyId messageKey = table.Keys().GetOrInsert(std::string_view("message"));

    constexpr std::string_view PREFIX = R"({"message":")";
    // NOLINTNEXTLINE(cert-msc32-c, cert-msc51-cpp, bugprone-random-generator-seed)
    std::mt19937 rng{0xC0FFEE5U};
    for (std::size_t first = 0; first < rows; first += BATCH_ROWS)
    {
        const std::size_t batchRows = std::min(BATCH_ROWS, rows - first);
        RowBatch batch;
        batch.firstLineNumber = first + 1;
        if (first == 0)
        {
            batch.newKeys.emplace_back("message");
        }
        batch.lines.reserve(batchRows);
        for (std::size_t i = 0; i < batchRows; ++i)
        {
            const std::uint32_t pick = rng();
            std::string message;
            if (pick % 10 == 0)
            {
                message = std::string(TIMEOUT_PREFIX) + std::to_string(100 + (rng() % 900)) + " ms";
                ++result->timeoutRows;
            }
            else
            {
                message = "request handled for user id=" + std::to_string(rng() % 100'000);
            }
            const auto length = static_cast<std::uint32_t>(message.size());
            const std::size_t lineId = source.AppendLine(std::string(PREFIX) + message + R"("})", std::string{});
            std::vector<CompactLogValue> values;
            values.push_back(CompactLogValue::MakeSlice(PREFIX.size(), length).WithKey(messageKey));
            batch.lines.emplace_back(std::move(values), source, lineId);
        }
        AppendFixtureBatch(table, std::move(batch));
    }
    if (table.RowCount() != rows || result->timeoutRows == 0)
    {
        throw std::runtime_error("the stream table was not built");
    }
    return result;
}

/**
 * A table of one column with rowCount rows, each holding one of values, picked by a generator with a fixed seed. The
 * configuration gives the column its type, so it does not depend on type detection.
 */
LogTable BuildPickTable(
    std::string_view fileName,
    std::size_t rowCount,
    const std::string &columnKey,
    ColumnType type,
    const std::vector<std::string> &values,
    std::uint32_t seed
)
{
    auto source = MemorySource("", fileName);
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(MakeColumn(columnKey, type, "{}"));
    const ColumnLayout manager(cfg.columns);

    LogTable table(manager);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // NOLINTNEXTLINE(cert-msc32-c, cert-msc51-cpp, bugprone-random-generator-seed)
    std::mt19937 rng{seed};
    std::uniform_int_distribution<std::size_t> pick{0, values.size() - 1};

    for (std::size_t base = 0; base < rowCount; base += BATCH_ROWS)
    {
        const std::size_t batchSize = std::min(BATCH_ROWS, rowCount - base);
        RowBatch batch;
        batch.firstLineNumber = base + 1;
        batch.lines.reserve(batchSize);
        for (std::size_t i = 0; i < batchSize; ++i)
        {
            batch.lines.push_back(MakeLine({{columnKey, std::string(values[pick(rng)])}}, keys, *sourcePtr));
        }
        if (base == 0)
        {
            batch.newKeys.emplace_back(columnKey);
        }
        AppendFixtureBatch(table, std::move(batch));
    }
    if (table.RowCount() != rowCount || keys.Find(columnKey) == INVALID_KEY_ID ||
        table.Layout().Columns()[0].type != type)
    {
        throw std::runtime_error("the " + columnKey + " table was not built");
    }
    return table;
}

std::unique_ptr<TableInput> MakeEnumInput()
{
    auto input = std::make_unique<TableInput>();
    // region is not a known level key, so the column stays an Enumeration column and exercises EnumRowPredicate.
    input->table = std::make_unique<LogTable>(BuildPickTable(
        "benchmark_log_filter_enum.json",
        ROW_COUNT,
        "region",
        ColumnType::Enumeration,
        {"info", "warn", "error", "debug"},
        0xC0FFEEU
    ));
    input->dict = input->Table().EnumDictionaries().Find(input->Table().Keys().Find("region"));
    if (input->dict == nullptr)
    {
        throw std::runtime_error("the enum table has no dictionary");
    }
    input->rank = std::make_unique<loglib::internal::EnumSortRank>(*input->dict);
    return input;
}

std::unique_ptr<TableInput> MakeLevelInput()
{
    auto input = std::make_unique<TableInput>();
    // All six canonical levels, so the level ranks cover the full range. The order is not the order of severity, so the
    // sort has permutation work to do.
    input->table = std::make_unique<LogTable>(BuildPickTable(
        "benchmark_log_filter_level.json",
        ROW_COUNT,
        "level",
        ColumnType::Level,
        {"info", "warn", "error", "debug", "trace", "fatal"},
        0xC0FFEE2U
    ));
    return input;
}

std::unique_ptr<TableInput> MakeStringInput()
{
    auto input = std::make_unique<TableInput>();
    // Messages with hits and misses in a stable ratio: the needle user-id is in three of the seven.
    input->table = std::make_unique<LogTable>(BuildPickTable(
        "benchmark_log_filter_string.json",
        ROW_COUNT,
        "msg",
        ColumnType::String,
        {
            "request handled for user-id=42",
            "request handled for guest, no auth",
            "cache miss on key=session-token",
            "user-id=17 logged out cleanly",
            "background sweep complete; 0 items dropped",
            "auth/token refresh ok, user-id=99",
            "shutdown signal received, draining queues",
        },
        0xABCDEF01U
    ));
    return input;
}

std::unique_ptr<TableInput> MakeRepeatedTextInput()
{
    // About 120 bytes each. The number near the end tells apart messages that start alike.
    constexpr std::size_t MESSAGES = 1'000;
    const std::array<std::string, 4> starts = {
        "the request to the payment service took longer than the limit and is sent again to another instance",
        "the request to the payment service was refused because the account has no credit left for this month",
        "connection to the database replica was lost while a transaction was open, so the transaction is rolled back",
        "the message was read from the queue twice, and the second copy is dropped because its id is already known",
    };
    std::vector<std::string> messages;
    messages.reserve(MESSAGES);
    for (std::size_t i = 0; i < MESSAGES; ++i)
    {
        messages.push_back(starts[i % starts.size()] + ", instance " + std::to_string(i));
    }
    auto input = std::make_unique<TableInput>();
    input->table = std::make_unique<LogTable>(
        BuildPickTable("benchmark_sort_repeated_text.json", ROW_COUNT, "msg", ColumnType::String, messages, 0xABCDEF02U)
    );
    return input;
}

/** The input of that name, shared by all the callers that ask for it while one of them still holds it. */
template <typename Input>
std::shared_ptr<LazyInput<Input>> SharedInput(const std::string &name, std::function<std::unique_ptr<Input>()> make)
{
    static std::map<std::string, std::weak_ptr<LazyInput<Input>>> inputs;
    auto &entry = inputs[name];
    std::shared_ptr<LazyInput<Input>> input = entry.lock();
    if (!input)
    {
        input = MakeLazy<Input>(std::move(make));
        entry = input;
    }
    return input;
}

} // namespace

SharedMixed SharedMixedTable(const Tier &tier)
{
    return SharedInput<MixedTable>("mixed " + std::to_string(tier.rows), [rows = tier.rows] {
        return BuildMixedTable(rows, "benchmark_table.json");
    });
}

SharedMixed SharedTextTable(const Tier &tier)
{
    return SharedInput<MixedTable>("text " + std::to_string(tier.rows), [rows = tier.rows] {
        return BuildMixedTable(rows, "benchmark_table_text.json", true);
    });
}

SharedMixed SharedStreamTable(const Tier &tier)
{
    return SharedInput<MixedTable>("stream " + std::to_string(tier.rows), [rows = tier.rows] {
        return BuildStreamTable(rows);
    });
}

SharedTable SharedEnumTable()
{
    return SharedInput<TableInput>("enum", MakeEnumInput);
}

SharedTable SharedLevelTable()
{
    return SharedInput<TableInput>("level", MakeLevelInput);
}

SharedTable SharedStringTable()
{
    return SharedInput<TableInput>("string", MakeStringInput);
}

SharedTable SharedRepeatedTextTable()
{
    return SharedInput<TableInput>("repeated text", MakeRepeatedTextInput);
}

} // namespace bench
