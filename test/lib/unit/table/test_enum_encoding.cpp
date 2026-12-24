#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>

#include <loglib/config/column.hpp>
#include <loglib/config/column_layout.hpp>
#include <loglib/config/filter_expression.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_data.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/row_batch.hpp>
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/table/internal/timestamp_backfill.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** Appends rows of the one column "code" to the table, batchRows at a time. */
void AppendCodeRows(TableWithSource &fixture, const std::vector<LogValue> &values, size_t batchRows)
{
    LogTable &table = fixture.table;
    for (size_t first = 0; first < values.size(); first += batchRows)
    {
        std::vector<std::vector<std::pair<std::string, LogValue>>> rows;
        rows.reserve(batchRows);
        for (size_t row = first; row < std::min(first + batchRows, values.size()); ++row)
        {
            rows.push_back({{"code", values[row]}});
        }
        const size_t knownKeys = table.Keys().Size();
        const size_t firstLine = table.RowCount() + 1;
        AppendFixtureBatch(table, BuildRowBatch(table.Keys(), *fixture.source, rows, knownKeys, firstLine));
    }
}

} // namespace

TEST_CASE("A streamed batch that promotes a column encodes the rows already there", "[enum_encoding]")
{
    // Two rows are enough to promote a column. The limits on the number and length of the values still apply.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    const std::string columnName = "tier";
    const std::vector<std::string> tiers = {"alpha", "beta", "gamma", "delta"};

    // Stream-mode threshold = 2: promote and back-fill every prior row.
    constexpr size_t FIRST_BATCH_ROWS = 8;
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, columnName, tiers, 1, FIRST_BATCH_ROWS, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    const KeyId tierKey = keys.Find(columnName);
    REQUIRE(tierKey != INVALID_KEY_ID);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tierKey).has_value());
    }

    // Subsequent batches encode incrementally; no back-fill or type change.
    constexpr size_t SECOND_BATCH_ROWS = 16;
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, columnName, tiers, FIRST_BATCH_ROWS + 1, SECOND_BATCH_ROWS, false)
    );

    REQUIRE(table.RowCount() == FIRST_BATCH_ROWS + SECOND_BATCH_ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tierKey).has_value());
    }
    const EnumDictionary *dict = table.EnumDictionaries().Find(tierKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == tiers.size());

    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const LogValue v = table.ValueAt(row, 0);
        const auto sv = AsStringView(v);
        REQUIRE(sv.has_value());
        CHECK(*sv == tiers[row % tiers.size()]);
    }
}

TEST_CASE("Enumeration detection keeps long string values readable", "[enum_encoding]")
{
    // The values are too long for the small string buffer, so ASan reports a read of a freed one if the encoding drops
    // the value before it is observed.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    // Each value is past the SSO threshold so the bytes live on the heap.
    const std::vector<std::string> levels = {
        "long-component-name-alpha-22",
        "long-component-name-beta-23",
        "long-component-name-gamma-24",
        "long-component-name-delta-25",
    };
    for (const auto &v : levels)
    {
        REQUIRE(v.size() > 15);
    }

    // Enough rows that every value before the promotion is observed.
    constexpr size_t ROWS = 320;
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", levels, 1, ROWS, true));

    REQUIRE(table.RowCount() == ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    const EnumDictionary *dict = table.EnumDictionaries().Find(levelKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == levels.size());

    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const LogValue v = table.ValueAt(row, 0);
        const auto sv = AsStringView(v);
        REQUIRE(sv.has_value());
        CHECK(*sv == levels[row % levels.size()]);
    }
}

TEST_CASE("A configured enumeration column encodes rows as they arrive", "[enum_encoding]")
{
    // The key is not a level key, so the column stays an enumeration.
    TableWithSource fixture({
        {
            .header = "category",
            .keys = {"category"},
            .printFormat = "{}",
            .type = ColumnType::Enumeration,
            .parseFormats = {},
        },
    });
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    const auto appendResult7 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "category", {"info", "warn"}, 1, 4, true));

    REQUIRE(table.RowCount() == 4);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    const KeyId categoryKey = keys.Find("category");
    REQUIRE(categoryKey != INVALID_KEY_ID);

    // The column is configured already, so every row is encoded as it arrives and none has to be rewritten.
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(categoryKey).has_value());
    }
    const EnumDictionary *dict = table.EnumDictionaries().Find(categoryKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == 2);

    CHECK_FALSE(RewrittenColumns(appendResult7).has_value());
}

TEST_CASE("One value over the dictionary limit turns an enumeration column into a string column", "[enum_encoding]")
{
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    LogTable table(mgr);
    // Small cap pins the boundary behaviour without bulk-filling.
    constexpr uint16_t TEST_CAP = 16;
    table.SetEnumValueCap(TEST_CAP);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    std::vector<std::string> capValues;
    capValues.reserve(TEST_CAP);
    for (uint16_t i = 0; i < TEST_CAP; ++i)
    {
        capValues.emplace_back("tag" + std::to_string(i));
    }
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "tag", capValues, 1, TEST_CAP, true));

    const KeyId tagKey = keys.Find("tag");
    REQUIRE(tagKey != INVALID_KEY_ID);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    REQUIRE(table.EnumDictionaries().Contains(tagKey));
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tagKey).has_value());
    }

    // One value over the limit turns the earlier cells back into text, and the column into a String column for good.
    const auto appendResult8 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "tag", {"never-seen"}, TEST_CAP + 1, 1, false));

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    CHECK_FALSE(table.EnumDictionaries().Contains(tagKey));
    REQUIRE(table.RowCount() == TEST_CAP + 1);

    for (uint16_t i = 0; i < TEST_CAP; ++i)
    {
        const LogValue v = table.ValueAt(i, 0);
        const auto sv = AsStringView(v);
        REQUIRE(sv.has_value());
        CHECK(*sv == capValues[i]);
        CHECK_FALSE(table.Data().Lines()[i].EnumValueIdOf(tagKey).has_value());
    }
    const LogValue lastValue = table.ValueAt(TEST_CAP, 0);
    REQUIRE(AsStringView(lastValue).has_value());
    CHECK(*AsStringView(lastValue) == "never-seen");
    CHECK_FALSE(table.Data().Lines()[TEST_CAP].EnumValueIdOf(tagKey).has_value());

    const auto backfillRangeOpt = RewrittenColumns(appendResult8);
    REQUIRE(backfillRangeOpt.has_value());
    if (backfillRangeOpt.has_value())
    {
        CHECK(backfillRangeOpt->first == 0);
        CHECK(backfillRangeOpt->second == 0);
    }
}

TEST_CASE("A column loaded as Any is never promoted", "[enum_encoding]")
{
    // A column loaded as Any is never promoted, however much the data looks like an enumeration.
    TableWithSource fixture(
        {{.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}}
    );
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    // Many rows with few values would promote the column, but Any was chosen by the user.
    constexpr size_t ROWS = 320;
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error", "debug"}, 1, ROWS, false)
    );

    REQUIRE(table.RowCount() == ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(levelKey));
}

TEST_CASE("A killed column with several keys stays killed when its first key arrives later", "[enum_encoding]")
{
    // A column with two keys that was killed through its alias must stay killed when the first key arrives in a later
    // batch.
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back({
        .header = "level",
        // "level" is canonical; "severity" is the alias.
        .keys = {"level", "severity"},
        .printFormat = "{}",
        .type = ColumnType::Enumeration,
        .parseFormats = {},
    });
    const ColumnLayout mgr(cfg.columns);

    LogTable table(mgr);
    constexpr uint16_t TEST_CAP = 4;
    table.SetEnumValueCap(TEST_CAP);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    // The first batch holds only the alias, with one value over the limit.
    std::vector<std::string> overflowValues;
    overflowValues.reserve(TEST_CAP + 1);
    for (uint16_t i = 0; i < TEST_CAP + 1; ++i)
    {
        overflowValues.emplace_back("sev-" + std::to_string(i));
    }
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "severity", overflowValues, 1, TEST_CAP + 1, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    // A String column is not promoted again.
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::String);

    // The second batch brings the key level with few values, which would be enough for a promotion.
    constexpr size_t MIN_ROWS_FOR_PROMOTION = 4096;
    const std::vector<std::string> fewLevelValues = {"info", "warn"};
    AppendFixtureBatch(
        table,
        BuildEnumBatch(
            keys, *sourcePtr, "level", fewLevelValues, TEST_CAP + 2, MIN_ROWS_FOR_PROMOTION + 1, /*announceNewKey=*/true
        )
    );

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(levelKey));
}

TEST_CASE("LogTable::Reset wipes the enum dictionary and trackers", "[enum_encoding]")
{
    // The key is not a level key, so that only the configured type is tested.
    TableWithSource fixture({
        {
            .header = "category",
            .keys = {"category"},
            .printFormat = "{}",
            .type = ColumnType::Enumeration,
            .parseFormats = {},
        },
    });
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"info", "warn"}, 1, 4, true));
    REQUIRE_FALSE(table.EnumDictionaries().Empty());
    {
        const KeyId categoryKid = table.Keys().Find("category");
        REQUIRE(categoryKid != INVALID_KEY_ID);
        const EnumDictionary *dict = table.EnumDictionaries().Find(categoryKid);
        REQUIRE(dict != nullptr);
        REQUIRE(dict->Size() > 0);
    }

    table.Reset();
    // The configured enumeration columns have their dictionaries again, empty until the next batch.
    CHECK(table.RowCount() == 0);
    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    {
        const KeyId categoryKid = table.Keys().Find("category");
        REQUIRE(categoryKid != INVALID_KEY_ID);
        const EnumDictionary *dict = table.EnumDictionaries().Find(categoryKid);
        REQUIRE(dict != nullptr);
        CHECK(dict->Empty());
    }
}

TEST_CASE("A column that overflowed stays a string column in later batches", "[enum_encoding]")
{
    // The overflow turns the column into a String column, which takes no part in detection.
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    constexpr uint16_t TEST_CAP = 8;
    table.SetEnumValueCap(TEST_CAP);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    // The first batch holds one value over the limit, so detection gives the column up.
    constexpr size_t MIN_ROWS_FOR_PROMOTION = 4096;
    std::vector<std::string> manyValues;
    manyValues.reserve(TEST_CAP + 1);
    for (uint16_t i = 0; i < TEST_CAP + 1; ++i)
    {
        manyValues.emplace_back("level-" + std::to_string(i));
    }
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", manyValues, 1, MIN_ROWS_FOR_PROMOTION, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::String);

    // Batch 2: cap-friendly data must NOT re-promote.
    std::vector<std::string> fewValues;
    fewValues.reserve(TEST_CAP);
    for (uint16_t i = 0; i < TEST_CAP; ++i)
    {
        fewValues.emplace_back("level-" + std::to_string(i));
    }
    AppendFixtureBatch(
        table,
        BuildEnumBatch(keys, *sourcePtr, "level", fewValues, MIN_ROWS_FOR_PROMOTION + 1, MIN_ROWS_FOR_PROMOTION, false)
    );
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);

    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(levelKey));
}

TEST_CASE("An enumeration column with several keys encodes one value for each row", "[enum_encoding]")
{
    // The two keys share one dictionary, and a row with both holds one encoded value.
    TableWithSource fixture({
        {
            .header = "severity",
            .keys = {"level", "severity"},
            .printFormat = "{}",
            .type = ColumnType::Enumeration,
            .parseFormats = {},
        },
    });
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"level", "severity"};
    batch.lines.push_back(
        MakeLine({{"level", std::string("info")}, {"severity", std::string("warn")}}, keys, *sourcePtr)
    );
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 1);
    const KeyId levelKey = keys.Find("level");
    const KeyId severityKey = keys.Find("severity");
    REQUIRE(levelKey != INVALID_KEY_ID);
    REQUIRE(severityKey != INVALID_KEY_ID);

    // The encoding stops at the first key of the column that the row holds.
    const auto &line = table.Data().Lines()[0];
    const bool levelDict = line.EnumValueIdOf(levelKey).has_value();
    const bool severityDict = line.EnumValueIdOf(severityKey).has_value();
    CHECK((levelDict ^ severityDict));

    // Only the encoded value enters the dictionary.
    const EnumDictionary *dict = table.EnumDictionaries().Find(levelKey);
    REQUIRE(dict != nullptr);
    REQUIRE(dict == table.EnumDictionaries().Find(severityKey));
    CHECK(dict->Size() == 1);
}

TEST_CASE("Appended data keeps the configured enumeration columns", "[enum_encoding]")
{
    // The keys of the enumeration columns have to be looked up again after appending, or they are lost in the merge.
    auto sourceA = MemorySource("");
    FileLineSource *sourceAPtr = sourceA.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    LogTable table(mgr);

    KeyIndex keysA;
    std::vector<LogLine> linesA;
    linesA.push_back(MakeLine({{"level", std::string("info")}}, keysA, *sourceAPtr));
    linesA.push_back(MakeLine({{"level", std::string("warn")}}, keysA, *sourceAPtr));
    linesA.push_back(MakeLine({{"level", std::string("info")}}, keysA, *sourceAPtr));
    linesA.push_back(MakeLine({{"level", std::string("error")}}, keysA, *sourceAPtr));
    LogData dataA(std::move(sourceA), std::move(linesA), std::move(keysA));

    AppendData(table, std::move(dataA));
    table.ApplyColumnMoves(table.FinishTypeDetection().columnMoves);

    REQUIRE(table.RowCount() == 4);
    const KeyId levelKey = table.Keys().Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(levelKey));
    const EnumDictionary *dict = table.EnumDictionaries().Find(levelKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == 3);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(levelKey).has_value());
    }
}

TEST_CASE("LogTable::EnumValueIdAt returns the dict id for DictRef slots", "[enum_encoding]")
{
    TableWithSource fixture({
        {
            .header = "level",
            .keys = {"level"},
            .printFormat = "{}",
            .type = ColumnType::Enumeration,
            .parseFormats = {},
        },
    });
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    const EnumDictionary *dict = table.EnumDictionaries().Find(levelKey);
    REQUIRE(dict != nullptr);

    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const auto vid = table.EnumValueIdAt(row, 0);
        REQUIRE(vid.has_value());
        const auto sv = AsStringView(table.ValueAt(row, 0));
        REQUIRE(sv.has_value());
        CHECK(dict->Resolve(*vid) == *sv);
    }

    CHECK_FALSE(table.EnumValueIdAt(table.RowCount(), 0).has_value());
    CHECK_FALSE(table.EnumValueIdAt(0, table.ColumnCount()).has_value());
}

TEST_CASE("LogTable::EnumValueIdAt returns nullopt for OwnedString slots", "[enum_encoding]")
{
    // Any without detection keeps the cells as text.
    TableWithSource fixture({
        {
            .header = "channel",
            .keys = {"channel"},
            .printFormat = "{}",
            .type = ColumnType::Any,
            .parseFormats = {},
            .visible = true,
            .levelMapping = {},
            .autoDetect = false,
        },
    });
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();
    // The new key is announced, so that the column finds its key id after the first batch.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "channel", {"alpha"}, 1, 4, true));

    REQUIRE(table.RowCount() == 4);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Any);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK_FALSE(table.EnumValueIdAt(row, 0).has_value());
    }
}

TEST_CASE("A single long value does not demote a detected enumeration column", "[enum_encoding]")
{
    // The limit on long values is a share of the rows, so one long line in an enumeration column leaves it promoted.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // 1/320 = 0.3% long values: well below the 1% tolerance.
    const std::string longValue(80, 'x');
    std::vector<std::string> values;
    values.reserve(320);
    values.push_back(longValue);
    for (size_t i = 1; i < 320; ++i)
    {
        values.emplace_back((i % 2) == 0 ? "alpha" : "beta");
    }
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tier"};
    for (const std::string &value : values)
    {
        batch.lines.push_back(MakeLine({{"tier", LogValue{value}}}, keys, *sourcePtr));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 320);
    // The long value stays a string.
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tierKey = keys.Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tierKey));
    const EnumDictionary *dict = table.EnumDictionaries().Find(tierKey);
    REQUIRE(dict != nullptr);
    // Dictionary holds {alpha, beta}; the long value never entered.
    CHECK(dict->Size() == 2);
}

TEST_CASE("A detected column with too many long values is demoted", "[enum_encoding]")
{
    // One value in ten is too long, which is over the limit once there are 50 rows.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    const std::string longValue(80, 'x');
    std::vector<std::string> values;
    values.reserve(200);
    for (size_t i = 0; i < 200; ++i)
    {
        // Every 10th row is over-cap.
        values.push_back((i % 10 == 0) ? longValue : "alpha");
    }
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tier"};
    for (const std::string &value : values)
    {
        batch.lines.push_back(MakeLine({{"tier", LogValue{value}}}, keys, *sourcePtr));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 200);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId tierKey = keys.Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(tierKey));
}

TEST_CASE("A pinned enumeration column accepts long values while there are few rows", "[enum_encoding]")
{
    // A pinned column follows the same rule. With 4 rows there are too few to judge, so it stays an enumeration
    // although half of its values are too long.
    TableWithSource fixture(
        {{.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}}
    );
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    const std::string longValue(80, 'q');
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "tag", {longValue, "short"}, 1, 4, true));

    // Below the min-sample threshold: column stays.
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tagKey = keys.Find("tag");
    REQUIRE(tagKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tagKey));
    const EnumDictionary *dict = table.EnumDictionaries().Find(tagKey);
    REQUIRE(dict != nullptr);
    // Only the short value enters the dictionary. The long one stays a string.
    CHECK(dict->Size() == 1);
}

TEST_CASE("A pinned enumeration column is demoted when long values pile up over batches", "[enum_encoding]")
{
    // The counts of a pinned column add up over the batches, and a pin does not protect it once there are enough rows.
    TableWithSource fixture(
        {{.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}}
    );
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    const std::string longValue(80, 'q');
    std::vector<std::string> values;
    values.reserve(100);
    for (size_t i = 0; i < 100; ++i)
    {
        // 10% long values: above the 1% tolerance, past the 50-sample min.
        values.push_back((i % 10 == 0) ? longValue : "short");
    }
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tag"};
    for (const std::string &value : values)
    {
        batch.lines.push_back(MakeLine({{"tag", LogValue{value}}}, keys, *sourcePtr));
    }
    const auto appendResult9 = table.AppendBatch(std::move(batch));

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId tagKey = keys.Find("tag");
    REQUIRE(tagKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(tagKey));
    // Demote fires the back-fill notification.
    REQUIRE(RewrittenColumns(appendResult9).has_value());
}

TEST_CASE("A sparse streamed column that starts late is still promoted", "[enum_encoding]")
{
    // Rows without the key come first. They must not settle the type of the column.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // Both keys are known up front, so feature is a column that takes part in detection although the first batch lacks
    // it.
    static_cast<void>(keys.GetOrInsert("unrelated"));
    static_cast<void>(keys.GetOrInsert("feature"));

    // The first batch holds no feature at all, so the column stays undecided.
    RowBatch batch1;
    batch1.firstLineNumber = 1;
    batch1.newKeys = {"unrelated", "feature"};
    for (size_t i = 0; i < 6; ++i)
    {
        batch1.lines.push_back(MakeLine({{"unrelated", LogValue{static_cast<int64_t>(i)}}}, keys, *sourcePtr));
    }
    AppendFixtureBatch(table, std::move(batch1));

    {
        const auto &columns = table.Layout().Columns();
        const auto featureCol = std::ranges::find_if(columns, [](const auto &c) { return c.header == "feature"; });
        REQUIRE(featureCol != columns.end());
        // Stays a candidate -- no premature route to a terminal type.
        CHECK(featureCol->type == ColumnType::Any);
        CHECK(featureCol->autoDetect);
    }

    // Two rows of the second batch hold the key, which is enough in a stream.
    RowBatch batch2;
    batch2.firstLineNumber = 7;
    for (size_t i = 0; i < 4; ++i)
    {
        const char *value = (i % 2 == 0) ? "info" : "warn";
        batch2.lines.push_back(MakeLine({{"feature", LogValue{std::string(value)}}}, keys, *sourcePtr));
    }
    AppendFixtureBatch(table, std::move(batch2));

    REQUIRE(table.RowCount() == 10);
    const auto &columns = table.Layout().Columns();
    const auto featureCol = std::ranges::find_if(columns, [](const auto &c) { return c.header == "feature"; });
    REQUIRE(featureCol != columns.end());
    CHECK(featureCol->type == ColumnType::Enumeration);
    const KeyId featureKey = keys.Find("feature");
    REQUIRE(featureKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(featureKey));
    const EnumDictionary *dict = table.EnumDictionaries().Find(featureKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == 2);
}

TEST_CASE("An optional column with many nulls is detected as an enumeration", "[enum_encoding]")
{
    // A null means that the row has no value. It counts neither for nor against the type.
    const size_t batchRows = GENERATE(size_t{10}, size_t{250}, size_t{2'000});
    CAPTURE(batchRows);
    const std::vector<std::string> words = {"timeout", "refused", "reset"};
    std::vector<LogValue> values;
    values.reserve(2'000);
    for (size_t row = 0; row < 2'000; ++row)
    {
        const bool isPresent = row % 10 == 3;
        values.push_back(isPresent ? LogValue{words[(row / 10) % words.size()]} : LogValue{std::monostate{}});
    }

    TableWithSource fixture;
    const LogTable &table = fixture.table;
    AppendCodeRows(fixture, values, batchRows);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    FinalizeFixture(fixture.table);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    const EnumDictionary *dict = table.EnumDictionaries().Find(table.Keys().Find("code"));
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == words.size());
    REQUIRE(table.RowCount() == values.size());
    CHECK(table.EnumValueIdAt(3, 0).has_value());
    CHECK_FALSE(table.EnumValueIdAt(4, 0).has_value());
    CHECK(std::holds_alternative<std::monostate>(table.ValueAt(4, 0)));
}

TEST_CASE("Nulls at the start leave a column undecided until a value arrives", "[enum_encoding]")
{
    TableWithSource fixture;
    const LogTable &table = fixture.table;
    AppendCodeRows(fixture, std::vector<LogValue>(100, LogValue{std::monostate{}}), 10);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    CHECK(table.IsAwaitingDetection(0));

    SECTION("Words make it an enumeration")
    {
        AppendCodeRows(fixture, {std::string("timeout"), std::string("refused"), std::string("timeout")}, 3);
        CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    }

    SECTION("Numbers make it an integer column")
    {
        AppendCodeRows(fixture, std::vector<LogValue>(20, LogValue{int64_t{500}}), 5);
        CHECK(table.Layout().Columns()[0].type == ColumnType::Integer);
    }

    SECTION("The end of the load does not decide it")
    {
        FinalizeFixture(fixture.table);
        CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    }
}

TEST_CASE("Nulls do not hide values that do not fit an enumeration", "[enum_encoding]")
{
    // One row in two is null. Of the 500 values, 10 do not fit, which is 2 % of the values but only 1 % of the rows.
    const LogValue misfit = GENERATE(LogValue{std::string(200, 'x')}, LogValue{int64_t{42}}, LogValue{true});
    std::vector<LogValue> values;
    values.reserve(1'000);
    for (size_t row = 0; row < 1'000; ++row)
    {
        const LogValue value = row % 100 == 51 ? misfit : LogValue{std::string(row % 4 == 1 ? "timeout" : "refused")};
        values.push_back(row % 2 == 1 ? value : LogValue{std::monostate{}});
    }

    TableWithSource fixture;
    AppendCodeRows(fixture, values, values.size());
    REQUIRE(fixture.table.ColumnCount() == 1);
    CHECK(fixture.table.Layout().Columns()[0].type == ColumnType::String);
}

TEST_CASE("Detection reads the next key of a column when the first one holds a null", "[enum_encoding]")
{
    TableWithSource fixture({
        {
            .header = "level",
            .keys = {"level", "severity"},
            .printFormat = "{}",
            .type = ColumnType::Any,
            .parseFormats = {},
        },
    });
    LogTable &table = fixture.table;
    const std::vector<std::vector<std::pair<std::string, LogValue>>> rows(
        20, {{"level", LogValue{std::monostate{}}}, {"severity", std::string("warn")}}
    );
    AppendFixtureBatch(table, BuildRowBatch(table.Keys(), *fixture.source, rows, 0, 1));

    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    CHECK(table.EnumValueIdAt(0, 0).has_value());
}

TEST_CASE("A column saved without auto-detection is left as it is", "[enum_encoding]")
{
    // Only a column of type Any with auto-detection takes part in it.
    TableWithSource fixture({
        {
            .header = "level",
            .keys = {"level"},
            .printFormat = "{}",
            .type = ColumnType::Any,
            .parseFormats = {},
            .visible = true,
            .levelMapping = {},
            .autoDetect = false,
        },
    });
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    // Enough rows to promote a column that takes part in detection.
    constexpr size_t ROWS = 320;
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 1, ROWS, false));

    REQUIRE(table.RowCount() == ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    CHECK_FALSE(table.Layout().Columns()[0].autoDetect);
    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(levelKey));
}

TEST_CASE("A pinned enumeration column encodes later batches without detection", "[enum_encoding]")
{
    // The key is not a level key, so the column stays an enumeration.
    TableWithSource fixture({
        {
            .header = "category",
            .keys = {"category"},
            .printFormat = "{}",
            .type = ColumnType::Enumeration,
            .parseFormats = {},
        },
    });
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"info", "warn"}, 1, 6, true));

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId categoryKey = keys.Find("category");
    REQUIRE(categoryKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(categoryKey));
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(categoryKey).has_value());
    }
}

namespace
{

/** A batch in which every row holds a number of the same kind under the column key. */
template <typename T>
RowBatch BuildNumericBatch(
    KeyIndex &keys, LineSource &source, const std::string &columnKey, T value, size_t rowCount, bool announceNewKey
)
{
    std::vector<std::vector<std::pair<std::string, LogValue>>> rows;
    rows.reserve(rowCount);
    for (size_t i = 0; i < rowCount; ++i)
    {
        rows.push_back({{columnKey, LogValue{value}}});
    }
    RowBatch batch = BuildRowBatch(keys, source, rows, announceNewKey ? 0 : keys.Size(), 1);
    if (!announceNewKey)
    {
        batch.newKeys.clear();
    }
    return batch;
}

} // namespace

TEST_CASE("A column of only integers is detected as Integer", "[enum_encoding]")
{
    // A column without any string is typed by the numbers it holds.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();
    // 8 rows comfortably exceeds scanCap (4) so the bail fires.
    AppendFixtureBatch(table, BuildNumericBatch<int64_t>(keys, *sourcePtr, "count", 42, 8, true));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Integer);
}

TEST_CASE("A column of only floating point numbers is detected as Floating", "[enum_encoding]")
{
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();
    AppendFixtureBatch(table, BuildNumericBatch<double>(keys, *sourcePtr, "ratio", 1.5, 8, true));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Floating);
}

TEST_CASE("A column of mixed numbers is detected as Number", "[enum_encoding]")
{
    // Integers and floating point numbers together give Number.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"value"};
    for (size_t i = 0; i < 8; ++i)
    {
        if (i % 2 == 0)
        {
            batch.lines.push_back(MakeLine({{"value", LogValue{int64_t{17}}}}, keys, *sourcePtr));
        }
        else
        {
            batch.lines.push_back(MakeLine({{"value", LogValue{2.5}}}, keys, *sourcePtr));
        }
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Number);
}

TEST_CASE("A column of only booleans is detected as Boolean", "[enum_encoding]")
{
    // Booleans have their own type.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"flag"};
    for (size_t i = 0; i < 8; ++i)
    {
        batch.lines.push_back(MakeLine({{"flag", LogValue{i % 2 == 0}}}, keys, *sourcePtr));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Boolean);
}

TEST_CASE("A column of booleans and numbers is detected as Any", "[enum_encoding]")
{
    // No single type fits both booleans and numbers.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"flag"};
    for (size_t i = 0; i < 8; ++i)
    {
        if (i % 2 == 0)
        {
            batch.lines.push_back(MakeLine({{"flag", LogValue{i % 4 == 0}}}, keys, *sourcePtr));
        }
        else
        {
            batch.lines.push_back(MakeLine({{"flag", LogValue{static_cast<int64_t>(i)}}}, keys, *sourcePtr));
        }
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
}

TEST_CASE("A column with many distinct values is detected as String", "[enum_encoding]")
{
    // More distinct values than a dictionary holds give a String column.
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    // Far more than the 64 values that a dictionary takes during detection.
    lines.reserve(600);
    for (size_t i = 0; i < 600; ++i)
    {
        lines.push_back(MakeLine({{"id", std::string("id-" + std::to_string(i))}}, keys, *sourcePtr));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    const LogTable table = TableFromData(std::move(data), MakeUnknownColumnManager("id"));

    REQUIRE(table.RowCount() == 600);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
}

TEST_CASE("A small streamed column of distinct values ends as an enumeration", "[enum_encoding]")
{
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value : {"a1", "a2", "a3"})
    {
        lines.push_back(MakeLine({{"id", std::string(value)}}, keys, *sourcePtr));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    const LogTable table = TableFromData(std::move(data), MakeUnknownColumnManager("id"));

    // A stream promotes a column after two rows, but the end of the load demotes an enumeration whose values never
    // repeat, so these three distinct values end as plain text.
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
}

TEST_CASE("A level column of distinct values stays a level column", "[enum_encoding]")
{
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value : {"info", "warn", "error"})
    {
        lines.push_back(MakeLine({{"level", std::string(value)}}, keys, *sourcePtr));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    const LogTable table = TableFromData(std::move(data), MakeUnknownColumnManager("level"));

    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
}

TEST_CASE("The end of a load promotes a small column that no batch promoted", "[enum_encoding]")
{
    // At the end of a load the rule is lenient, so a file of 4 rows gives an enumeration.
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.push_back(MakeLine({{"tier", std::string("alpha")}}, keys, *sourcePtr));
    lines.push_back(MakeLine({{"tier", std::string("beta")}}, keys, *sourcePtr));
    lines.push_back(MakeLine({{"tier", std::string("alpha")}}, keys, *sourcePtr));
    lines.push_back(MakeLine({{"tier", std::string("beta")}}, keys, *sourcePtr));
    LogData data(std::move(source), std::move(lines), std::move(keys));

    LogTable table = TableFromData(std::move(data), MakeUnknownColumnManager("tier"));

    REQUIRE(table.RowCount() == 4);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tierKey = table.Keys().Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tierKey));
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(tierKey).has_value());
    }
}

TEST_CASE("A column with one row stays undecided at the end of a load", "[enum_encoding]")
{
    // The lenient rule needs two rows, so a later load can still decide.
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.push_back(MakeLine({{"tier", std::string("alpha")}}, keys, *sourcePtr));
    LogData data(std::move(source), std::move(lines), std::move(keys));

    const LogTable table = TableFromData(std::move(data), MakeUnknownColumnManager("tier"));

    REQUIRE(table.RowCount() == 1);
    REQUIRE(table.ColumnCount() == 1);
    const auto &col = table.Layout().Columns()[0];
    CHECK(col.type == ColumnType::Any);
    CHECK(col.autoDetect);
}

TEST_CASE("A file of 100 rows promotes a column with two values", "[enum_encoding]")
{
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.reserve(100);
    for (size_t i = 0; i < 100; ++i)
    {
        lines.push_back(MakeLine({{"tier", std::string(i % 2 == 0 ? "alpha" : "beta")}}, keys, *sourcePtr));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    const LogTable table = TableFromData(std::move(data), MakeUnknownColumnManager("tier"));

    REQUIRE(table.RowCount() == 100);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
}

TEST_CASE("The end of a load demotes a small enumeration column with mostly long values", "[enum_encoding]")
{
    // A batch judges long values only from 50 rows on. The end of the load judges them however few the rows are.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    const std::string longValue(80, 'q');
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"message"};
    for (size_t i = 0; i < 30; ++i)
    {
        // Mostly too long, with one short value that lets the column be promoted.
        const std::string value = (i == 1) ? "short" : longValue;
        batch.lines.push_back(MakeLine({{"message", LogValue{value}}}, keys, *sourcePtr));
    }
    AppendFixtureBatch(table, std::move(batch));

    // Too few rows for a batch to demote the column.
    REQUIRE(table.RowCount() == 30);
    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    // End-of-parse sweep demotes via the relaxed health check.
    FinalizeFixture(table);

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId messageKey = keys.Find("message");
    REQUIRE(messageKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(messageKey));
}

TEST_CASE("The end of a load keeps a small enumeration column with short values", "[enum_encoding]")
{
    // Short values that repeat stay an enumeration.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tier"};
    for (size_t i = 0; i < 30; ++i)
    {
        batch.lines.push_back(MakeLine({{"tier", std::string(i % 2 == 0 ? "alpha" : "beta")}}, keys, *sourcePtr));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    FinalizeFixture(table);

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tierKey = keys.Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tierKey));
}

TEST_CASE("The end of a load does not demote a pinned enumeration column", "[enum_encoding]")
{
    // The end of a load respects a pin. Only the dictionary limit and a batch with at least 50 rows override it.
    TableWithSource fixture({
        {
            .header = "tag",
            .keys = {"tag"},
            .printFormat = "{}",
            .type = ColumnType::Enumeration,
            .parseFormats = {},
            .autoDetect = false,
        },
    });
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();
    const std::string longValue(80, 'q');
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tag"};
    // Every value is too long, which would demote a detected column.
    for (size_t i = 0; i < 30; ++i)
    {
        batch.lines.push_back(MakeLine({{"tag", LogValue{longValue}}}, keys, *sourcePtr));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    FinalizeFixture(table);

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.Layout().Columns()[0].autoDetect);
}

TEST_CASE("Renaming a column while streaming keeps its detection state", "[enum_encoding]")
{
    // The detection state belongs to the key of the column, not to its header. One row comes before the rename and one
    // after, so the column is promoted only if the first row is still counted.
    TableWithSource fixture;
    LogTable &table = fixture.table;
    FileLineSource *sourcePtr = fixture.source;

    KeyIndex &keys = table.Keys();

    // One row is one short of a promotion. The key is not a level key, so the column becomes an enumeration.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"first"}, /*firstLineNumber*/ 1, 1, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Any);
    REQUIRE(table.Layout().Columns()[0].autoDetect == true);

    // Rename the display header out from under the running tracker.
    table.SetColumnHeader(0, "Display Name");

    // The second row completes the two that a promotion needs.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"second"}, 2, 1, false));

    const auto &column = table.Layout().Columns()[0];
    CHECK(column.type == ColumnType::Enumeration);
    CHECK(column.header == "Display Name"); // rename survives the promote
    const KeyId categoryKey = keys.Find("category");
    REQUIRE(categoryKey != INVALID_KEY_ID);
    CHECK(table.EnumDictionaries().Contains(categoryKey));
}

TEST_CASE("A large batch keeps long values and other types beside the encoded ones", "[enum_encoding]")
{
    TableWithSource fixture(
        {{.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}}
    );
    LogTable &table = fixture.table;
    // Enough rows in one batch that they are encoded on several threads.
    constexpr size_t ROWS = 10'000;
    const std::string longValue(100, 'x');
    const auto valueOf = [&](size_t row) -> LogValue {
        if (row % 1000 == 500)
        {
            return longValue;
        }
        if (row % 1000 == 700)
        {
            return int64_t{7};
        }
        // A value that first appears late, among values that the dictionary already holds.
        if (row == 6000)
        {
            return std::string("late");
        }
        return std::string(row % 2 == 0 ? "even" : "odd");
    };
    std::vector<std::vector<std::pair<std::string, LogValue>>> rows;
    rows.reserve(ROWS);
    for (size_t row = 0; row < ROWS; ++row)
    {
        rows.push_back({{"tag", valueOf(row)}});
    }
    AppendFixtureBatch(table, BuildRowBatch(table.Keys(), *fixture.source, rows, 0, 1));

    REQUIRE(table.RowCount() == ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const auto lookup = table.ResolveEnumColumn(0);
    REQUIRE(lookup.dictionary != nullptr);
    CHECK(lookup.dictionary->Size() == 3);
    CHECK(table.EnumValueIdAt(0, 0) == EnumValueId{0});
    CHECK(table.EnumValueIdAt(1, 0) == EnumValueId{1});
    CHECK(table.EnumValueIdAt(6000, 0) == EnumValueId{2});
    CHECK_FALSE(table.EnumValueIdAt(9500, 0).has_value());
    CHECK(table.FormattedValueAt(9500, 0) == longValue);
    CHECK_FALSE(table.EnumValueIdAt(9700, 0).has_value());
    CHECK(table.ValueAt(9700, 0) == LogValue{int64_t{7}});
    CHECK(table.FormattedValueAt(9999, 0) == "odd");
}

TEST_CASE("Several enumeration columns in large batches encode as they do in small ones", "[enum_encoding]")
{
    // All enumeration columns of a batch are encoded together, and a large batch on several threads. New values must
    // still get their ids in row order, column by column, and a column that overflows must not disturb the others.
    constexpr size_t ROWS = 6'000;
    const auto cellsOf = [](size_t row) {
        std::vector<std::pair<std::string, LogValue>> cells;
        cells.emplace_back("host", std::string("host-") + std::to_string((row * 7919) % 53));
        if (row % 3 != 0)
        {
            // Two keys of one column.
            cells.emplace_back(row % 2 == 0 ? "level" : "severity", std::string(row % 5 == 0 ? "error" : "info"));
        }
        // More distinct values than a dictionary holds, but only from the second half on.
        cells.emplace_back("path", "/p/" + std::to_string(row < ROWS / 2 ? row % 10 : row));
        cells.emplace_back("zone", std::string(row % 1'500 == 1'400 ? std::string(100, 'z') : "eu"));
        return cells;
    };
    const auto load = [&](TableWithSource &fixture, size_t batchRows) {
        for (size_t first = 0; first < ROWS; first += batchRows)
        {
            std::vector<std::vector<std::pair<std::string, LogValue>>> rows;
            for (size_t row = first; row < std::min(first + batchRows, ROWS); ++row)
            {
                rows.push_back(cellsOf(row));
            }
            AppendFixtureBatch(fixture.table, BuildRowBatch(fixture.table.Keys(), *fixture.source, rows, 0, first + 1));
        }
    };
    const auto column = [](const std::string &name, std::vector<std::string> keys, ColumnType type) {
        return Column{.header = name, .keys = std::move(keys), .printFormat = "{}", .type = type, .parseFormats = {}};
    };
    const std::vector<Column> columns = {
        column("host", {"host"}, ColumnType::Enumeration),
        column("level", {"level", "severity"}, ColumnType::Level),
        column("path", {"path"}, ColumnType::Enumeration),
        column("zone", {"zone"}, ColumnType::Enumeration),
    };
    TableWithSource small(columns);
    load(small, 100);
    TableWithSource large(columns);
    load(large, ROWS / 2);

    REQUIRE(small.table.RowCount() == ROWS);
    REQUIRE(large.table.RowCount() == ROWS);
    CHECK(large.table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK(large.table.Layout().Columns()[2].type == ColumnType::String);
    size_t differences = 0;
    for (size_t index = 0; index < columns.size(); ++index)
    {
        CHECK(large.table.Layout().Columns()[index].type == small.table.Layout().Columns()[index].type);
        for (size_t row = 0; row < ROWS; ++row)
        {
            differences += large.table.EnumValueIdAt(row, index) == small.table.EnumValueIdAt(row, index) ? 0U : 1U;
            differences +=
                large.table.FormattedValueAt(row, index) == small.table.FormattedValueAt(row, index) ? 0U : 1U;
        }
    }
    CHECK(differences == 0);
    CHECK(large.table.FormattedValueAt(1'400, 3) == std::string(100, 'z'));
    CHECK(large.table.FormattedValueAt(ROWS - 1, 2) == "/p/" + std::to_string(ROWS - 1));
}

TEST_CASE("Columns that share a key encode its value one column after the other", "[enum_encoding]")
{
    // A shared cell belongs to the first column that lists its key. The second column must not encode it with its own
    // dictionary first, because the cell would then hold an id that the first dictionary does not know.
    const auto column = [](const std::string &name, std::vector<std::string> keys, ColumnType type) {
        return Column{.header = name, .keys = std::move(keys), .printFormat = "{}", .type = type, .parseFormats = {}};
    };
    const auto firstType = GENERATE(ColumnType::Enumeration, ColumnType::Any);
    TableWithSource fixture(
        {column("first", {"a", "shared"}, firstType), column("second", {"b", "shared"}, ColumnType::Enumeration)}
    );
    const auto load = [&](const std::vector<std::vector<std::pair<std::string, LogValue>>> &rows, size_t firstLine) {
        AppendFixtureBatch(fixture.table, BuildRowBatch(fixture.table.Keys(), *fixture.source, rows, 0, firstLine));
    };
    // Only the second column learns the value y here.
    load({{{"a", std::string("p")}, {"b", std::string("x")}}, {{"b", std::string("y")}}}, 1);
    load({{{"shared", std::string("y")}}, {{"shared", std::string("y")}}}, 3);

    REQUIRE(fixture.table.RowCount() == 4);
    for (size_t row = 2; row < 4; ++row)
    {
        INFO("row " << row);
        CHECK(fixture.table.FormattedValueAt(row, 0) == "y");
        CHECK(fixture.table.FormattedValueAt(row, 1) == "y");
    }
}
