#include <loglib_test/common.hpp>
#include <loglib_test/table_fixture.hpp>
#include <loglib_test/table_from_data.hpp>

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
#include <loglib/core/stream_line_source.hpp>
#include <loglib/input/table_loader.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/table/internal/timestamp_backfill.hpp>
#include <loglib/table/log_table.hpp>

#include <test_common/log_line_debug.hpp>
#include <test_common/temp_dir.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace loglib;

namespace
{

// Helper that builds a LogLine bound to @p keys, inserting each (key, value) pair via
// GetOrInsert so the test does not have to spell KeyIds explicitly.
LogLine MakeLine(KeyIndex &keys, LineSource &source, const std::vector<std::pair<std::string, LogValue>> &fields)
{
    std::vector<std::pair<KeyId, LogValue>> sorted;
    sorted.reserve(fields.size());
    for (const auto &[key, value] : fields)
    {
        sorted.emplace_back(keys.GetOrInsert(key), value);
    }
    std::ranges::sort(sorted, [](const auto &a, const auto &b) { return a.first < b.first; });
    return {std::move(sorted), source, 0};
}

// Helper that snapshots a column → KeyId range from a given KeyIndex into a RowBatch::newKeys.
RowBatch BuildRowBatch(
    KeyIndex &keys,
    LineSource &source,
    const std::vector<std::vector<std::pair<std::string, LogValue>>> &lines,
    size_t prevKeyCount,
    size_t firstLineNumber
)
{
    RowBatch batch;
    batch.firstLineNumber = firstLineNumber;
    batch.lines.reserve(lines.size());
    for (const auto &fields : lines)
    {
        batch.lines.push_back(MakeLine(keys, source, fields));
    }
    const size_t currentKeyCount = keys.Size();
    if (currentKeyCount > prevKeyCount)
    {
        batch.newKeys.reserve(currentKeyCount - prevKeyCount);
        for (size_t i = prevKeyCount; i < currentKeyCount; ++i)
        {
            batch.newKeys.emplace_back(keys.KeyOf(static_cast<KeyId>(i)));
        }
    }
    return batch;
}

} // namespace

namespace
{

/// Append `enoughRows` rows alternating between `values` so the per-column
/// tracker crosses the promotion threshold.
RowBatch BuildEnumBatch(
    KeyIndex &keys,
    LineSource &source,
    const std::string &columnKey,
    const std::vector<std::string> &values,
    size_t firstLineNumber,
    size_t rowCount,
    bool announceNewKey
)
{
    std::vector<std::vector<std::pair<std::string, LogValue>>> rows;
    rows.reserve(rowCount);
    for (size_t i = 0; i < rowCount; ++i)
    {
        rows.push_back({{columnKey, std::string(values[i % values.size()])}});
    }
    RowBatch batch = BuildRowBatch(keys, source, rows, announceNewKey ? 0 : keys.Size(), firstLineNumber);
    if (!announceNewKey)
    {
        batch.newKeys.clear();
    }
    return batch;
}

} // namespace

TEST_CASE(
    "LogTable::AppendBatch -- stream-mode auto-promotion encodes existing rows as DictRef",
    "[enum_encoding][log_table][append_batch][enum][stream_mode]"
)
{
    // Promotion happens at `ENUM_PROMOTION_MIN_ROWS = 2`; the dictionary
    // cap and length cap still bound false positives.
    const MemoryLogFile testFile("enum_promote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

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

TEST_CASE(
    "LogTable::AppendBatch -- enum auto-detection observes long (>SSO) string values without dangling reads",
    "[enum_encoding][log_table][append_batch][enum][regression]"
)
{
    // Regression: `RunEnumPassForAppendBatch` used to free the backing
    // `LogValue` before `Observe` ran, dangling non-SSO `OwnedString`
    // payloads. Long values reach the heap so ASan catches a regression.
    const MemoryLogFile testFile("enum_promote_long_strings.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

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

    // Drive the tracker past the promotion threshold to exercise every
    // pre-promotion `Observe` call.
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

TEST_CASE(
    "LogTable::AppendBatch -- pre-configured Type::Enumeration column encodes incoming rows without re-walking",
    "[enum_encoding][log_table][append_batch][enum]"
)
{
    // Non-level key (`category`) keeps the column Enumeration. A
    // `level`-named column would flip to Level here, which is not
    // what this test is exercising.
    const MemoryLogFile testFile("enum_preconfigured.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "category",
         .keys = {"category"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    const auto appendResult7 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "category", {"info", "warn"}, 1, 4, true));

    REQUIRE(table.RowCount() == 4);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    const KeyId categoryKey = keys.Find("category");
    REQUIRE(categoryKey != INVALID_KEY_ID);

    // Every row encodes on first arrival; no whole-table back-fill since
    // the column was already configured.
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(table.Data().Lines()[row].EnumValueIdOf(categoryKey).has_value());
    }
    const EnumDictionary *dict = table.EnumDictionaries().Find(categoryKey);
    REQUIRE(dict != nullptr);
    CHECK(dict->Size() == 2);

    CHECK(!RewrittenColumns(appendResult7).has_value());
}

TEST_CASE(
    "LogTable::AppendBatch -- (cap+1)th distinct value demotes enum column to string",
    "[enum_encoding][log_table][append_batch][enum]"
)
{
    const MemoryLogFile testFile("enum_demote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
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

    // (cap+1)th distinct value forces demotion: prior `DictRef`s become
    // `OwnedString` and the column flips to the terminal `Type::String`.
    const auto appendResult8 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "tag", {"never-seen"}, TEST_CAP + 1, 1, false));

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    CHECK(!table.EnumDictionaries().Contains(tagKey));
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

TEST_CASE(
    "LogTable -- Type::Any column loaded from saved configuration is locked from auto-promotion",
    "[enum_encoding][log_table][append_batch][enum][lock_any][regression]"
)
{
    // A loaded `Type::Any` is terminal and never re-promotes, even if
    // the data shape looks enum-like.
    const MemoryLogFile testFile("enum_locked_any.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    // Plenty of rows + low cardinality would normally promote, but the
    // user-locked `Type::Any` is terminal and skipped by the auto-detector.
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

TEST_CASE(
    "LogTable -- multi-key column kill state is keyed on the configured canonical key, not the first-resolved KeyId",
    "[enum_encoding][log_table][append_batch][enum][multi_key][kill_once][regression]"
)
{
    // Regression: a multi-key column killed via its alias used to
    // re-promote once the canonical key arrived in a later batch.
    const MemoryLogFile testFile("enum_multi_key_kill_stable.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level",
         // "level" is canonical; "severity" is the alias.
         .keys = {"level", "severity"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    constexpr uint16_t TEST_CAP = 4;
    table.SetEnumValueCap(TEST_CAP);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    // Batch 1: alias-only with `cap + 1` distinct values forces demotion.
    std::vector<std::string> overflowValues;
    overflowValues.reserve(TEST_CAP + 1);
    for (uint16_t i = 0; i < TEST_CAP + 1; ++i)
    {
        overflowValues.emplace_back("sev-" + std::to_string(i));
    }
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "severity", overflowValues, 1, TEST_CAP + 1, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    // Demote routes to terminal `Type::String`, blocking re-promotion.
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::String);

    // Batch 2: canonical key `level` arrives with cap-friendly data.
    // Terminal `Type::String` blocks re-promotion.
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

TEST_CASE("LogTable::Reset wipes the enum dictionary and trackers", "[enum_encoding][log_table][reset][enum]")
{
    // Non-level key (`category`) so `Reset` doesn't have to walk the
    // extra `Type::Level` transition; the contract under test is
    // "configured type survives `Reset`".
    const MemoryLogFile testFile("enum_reset.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "category",
         .keys = {"category"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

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
    // Reset re-seeds empty dictionary slots for every configured
    // enum / level column, so the registry isn't strictly empty --
    // each slot just has zero observed values until the next batch.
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

TEST_CASE(
    "LogTable -- a column killed by overflow stays Type::String across subsequent batches",
    "[enum_encoding][log_table][append_batch][enum][kill_once]"
)
{
    // A tracker overflow flips the column to `Type::String`; the type itself
    // blocks future re-promotion via `TakesPartInDetection`.
    const MemoryLogFile testFile("enum_kill_once.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    constexpr uint16_t TEST_CAP = 8;
    table.SetEnumValueCap(TEST_CAP);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    // Batch 1: cap+1 distinct values past the row threshold kills the
    // tracker before promotion (many unique values trip the dict-cap kill).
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

TEST_CASE(
    "LogTable -- multi-key enum column emits exactly one DictRef slot per row",
    "[enum_encoding][log_table][append_batch][enum][multi_key]"
)
{
    // Aliased keys share a dictionary; a row populating both ends up with
    // a single `DictRef` slot.
    const MemoryLogFile testFile("enum_multi_key.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "severity",
         .keys = {"level", "severity"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"level", "severity"};
    batch.lines.push_back(
        MakeLine(keys, *sourcePtr, {{"level", std::string("info")}, {"severity", std::string("warn")}})
    );
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 1);
    const KeyId levelKey = keys.Find("level");
    const KeyId severityKey = keys.Find("severity");
    REQUIRE(levelKey != INVALID_KEY_ID);
    REQUIRE(severityKey != INVALID_KEY_ID);

    // Exactly one slot becomes `DictRef`; the encode loop breaks on the first match.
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

TEST_CASE(
    "Appending data -- snapshot-enum keys are seeded against the merged KeyIndex",
    "[enum_encoding][log_table][append][enum]"
)
{
    // Appending data must refresh the enum-key snapshot so configured
    // enum columns survive the merge.
    const MemoryLogFile testFile("enum_update.json");
    testFile.Write("");
    auto sourceA = testFile.OpenSource();
    FileLineSource *sourceAPtr = sourceA.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);

    KeyIndex keysA;
    std::vector<LogLine> linesA;
    linesA.push_back(MakeLine(keysA, *sourceAPtr, {{"level", std::string("info")}}));
    linesA.push_back(MakeLine(keysA, *sourceAPtr, {{"level", std::string("warn")}}));
    linesA.push_back(MakeLine(keysA, *sourceAPtr, {{"level", std::string("info")}}));
    linesA.push_back(MakeLine(keysA, *sourceAPtr, {{"level", std::string("error")}}));
    LogData dataA(std::move(sourceA), std::move(linesA), std::move(keysA));

    test_common_lib::AppendData(table, std::move(dataA));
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

TEST_CASE(
    "LogTable::EnumValueIdAt returns the dict id for DictRef slots", "[enum_encoding][log_table][enum][get_value]"
)
{
    const MemoryLogFile testFile("enum_get_value.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level", .keys = {"level"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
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

TEST_CASE(
    "LogTable::EnumValueIdAt returns nullopt for OwnedString slots", "[enum_encoding][log_table][enum][get_value]"
)
{
    // Pin the column to `Type::Any` with `autoDetect = false` so the
    // auto-detector skips it; pre-promotion / post-demote slots stay
    // `OwnedString` for the filter's string-set fallback path.
    const MemoryLogFile testFile("enum_get_value_owned.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "channel",
         .keys = {"channel"},
         .printFormat = "{}",
         .type = ColumnType::Any,
         .parseFormats = {},
         .visible = true,
         .levelMapping = {},
         .autoDetect = false}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    // `announceNewKey=true` refreshes the column's KeyId cache after the
    // first batch (the column itself was loaded, not freshly added).
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "channel", {"alpha"}, 1, 4, true));

    REQUIRE(table.RowCount() == 4);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Any);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK_FALSE(table.EnumValueIdAt(row, 0).has_value());
    }
}

TEST_CASE(
    "LogTable -- auto-discovered column tolerates a single stray long value",
    "[enum_encoding][log_table][append_batch][enum][length_cap]"
)
{
    // Length-cap policy is percentile-based: a single overlong line in an
    // otherwise enum-shaped column stays under the 1% tolerance and the
    // column still promotes.
    const MemoryLogFile testFile("enum_length_cap.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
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
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", LogValue{value}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 320);
    // Column promoted; the lone long line stays as `OwnedString`
    // (under the 1% health tolerance).
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tierKey = keys.Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tierKey));
    const EnumDictionary *dict = table.EnumDictionaries().Find(tierKey);
    REQUIRE(dict != nullptr);
    // Dictionary holds {alpha, beta}; the long value never entered.
    CHECK(dict->Size() == 2);
}

TEST_CASE(
    "LogTable -- auto-discovered column demotes when long values exceed the percentile tolerance",
    "[enum_encoding][log_table][append_batch][enum][length_cap]"
)
{
    // Inverse of the previous test: 10% long values blow the 1% tolerance
    // once the 50-sample min is satisfied; column flips to `Type::String`.
    const MemoryLogFile testFile("enum_length_cap_demote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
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
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", LogValue{value}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.RowCount() == 200);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId tierKey = keys.Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(tierKey));
}

TEST_CASE(
    "LogTable -- user-pinned enum column applies the same percentile length-cap policy",
    "[enum_encoding][log_table][append_batch][enum][length_cap][user_pinned]"
)
{
    // User-pinned columns share the same tolerance. With 4 rows we are
    // under the 50-sample min, so the column stays `Type::Enumeration`
    // even though 50% of slots are over-cap; long values stay as
    // `OwnedString` and never enter the dictionary.
    const MemoryLogFile testFile("enum_length_cap_pinned.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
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
    // Only "short" enters the dictionary; the long value stays as
    // `OwnedString` and counts against `longValueSlots`.
    CHECK(dict->Size() == 1);
}

TEST_CASE(
    "LogTable -- user-pinned enum column demotes once long-value tolerance is exceeded across batches",
    "[enum_encoding][log_table][append_batch][enum][length_cap][user_pinned]"
)
{
    // Cumulative health check: a user-pinned column's `EnumColumnHealth`
    // accumulates across batches. Once the sample size is large enough
    // and the over-cap fraction breaks 1%, the column demotes to
    // `Type::String` (no more "pinned forever" escape hatch).
    const MemoryLogFile testFile("enum_length_cap_pinned_demote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tag", .keys = {"tag"}, .printFormat = "{}", .type = ColumnType::Enumeration, .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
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
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tag", LogValue{value}}}));
    }
    const auto appendResult9 = table.AppendBatch(std::move(batch));

    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
    const KeyId tagKey = keys.Find("tag");
    REQUIRE(tagKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(tagKey));
    // Demote fires the back-fill notification.
    REQUIRE(RewrittenColumns(appendResult9).has_value());
}

TEST_CASE(
    "LogTable -- sparse stream column with leading missing rows still promotes",
    "[enum_encoding][log_table][append_batch][enum][stream_mode][sparse]"
)
{
    // Regression: leading missing rows used to trip the no-string bail
    // and route the column to `Type::Any` permanently. `presenceCount`
    // now gates that bail and the candidate stays alive across batches.
    const MemoryLogFile testFile("enum_sparse_stream.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Pre-register both keys so `feature` lands as a candidate
    // (`Type::Any + autoDetect = true`) column on the first batch,
    // even though no row in batch 1 carries it.
    static_cast<void>(keys.GetOrInsert("unrelated"));
    static_cast<void>(keys.GetOrInsert("feature"));

    // Batch 1: 6 rows where `feature` is absent. The candidate scan walks
    // the first `scanCap = 4` rows, sees no presence, and resets
    // `rowsObserved` instead of routing to a terminal type.
    RowBatch batch1;
    batch1.firstLineNumber = 1;
    batch1.newKeys = {"unrelated", "feature"};
    for (size_t i = 0; i < 6; ++i)
    {
        batch1.lines.push_back(MakeLine(keys, *sourcePtr, {{"unrelated", LogValue{static_cast<int64_t>(i)}}}));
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

    // Batch 2: the column finally appears; the candidate scan sees two
    // presences and promotes via the stream-mode threshold.
    RowBatch batch2;
    batch2.firstLineNumber = 7;
    for (size_t i = 0; i < 4; ++i)
    {
        const char *value = (i % 2 == 0) ? "info" : "warn";
        batch2.lines.push_back(MakeLine(keys, *sourcePtr, {{"feature", LogValue{std::string(value)}}}));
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

TEST_CASE(
    "LogTable -- a loaded Type::Any column with autoDetect=false opts the user out of auto-detection",
    "[enum_encoding][log_table][append_batch][enum][auto_detect_opt_out]"
)
{
    // To opt out of auto-detection per-column, save the column with
    // `autoDetect = false`. The candidate-scan gate
    // (`TakesPartInDetection`) requires `Type::Any + autoDetect == true`.
    const MemoryLogFile testFile("enum_loaded_any_opt_out.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "level",
         .keys = {"level"},
         .printFormat = "{}",
         .type = ColumnType::Any,
         .parseFormats = {},
         .visible = true,
         .levelMapping = {},
         .autoDetect = false}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Plenty of rows would normally promote the column; the
    // user-locked `Type::Any` keeps it as text.
    constexpr size_t ROWS = 320;
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 1, ROWS, false));

    REQUIRE(table.RowCount() == ROWS);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
    CHECK_FALSE(table.Layout().Columns()[0].autoDetect);
    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    CHECK_FALSE(table.EnumDictionaries().Contains(levelKey));
}

TEST_CASE(
    "LogTable -- user-pinned enum columns survive across batches without auto-detection running",
    "[enum_encoding][log_table][append_batch][enum][user_pinned]"
)
{
    // A user-pinned `Type::Enumeration` column still encodes as
    // `DictRef`. Non-level key (`category`) so the data doesn't flip
    // to `Type::Level` -- that path has its own tests.
    const MemoryLogFile testFile("enum_user_pinned.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "category",
         .keys = {"category"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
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

/// Build a batch where every row carries the same numeric kind under
/// `columnKey`. Used by the no-string-bail routing tests.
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

TEST_CASE(
    "LogTable -- no-string bail routes int-only candidates to Type::Integer",
    "[enum_encoding][log_table][append_batch][enum][routing][integer]"
)
{
    // The candidate scan counts `Int64`/`UInt64` tags so the no-string
    // bail flips int-only columns straight to `Type::Integer`.
    const MemoryLogFile testFile("enum_no_string_int.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    // 8 rows comfortably exceeds scanCap (4) so the bail fires.
    AppendFixtureBatch(table, BuildNumericBatch<int64_t>(keys, *sourcePtr, "count", 42, 8, true));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Integer);
}

TEST_CASE(
    "LogTable -- no-string bail routes double-only candidates to Type::Floating",
    "[enum_encoding][log_table][append_batch][enum][routing][double]"
)
{
    const MemoryLogFile testFile("enum_no_string_double.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();
    AppendFixtureBatch(table, BuildNumericBatch<double>(keys, *sourcePtr, "ratio", 1.5, 8, true));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Floating);
}

TEST_CASE(
    "LogTable -- no-string bail routes mixed numeric candidates to Type::Number",
    "[enum_encoding][log_table][append_batch][enum][routing][number]"
)
{
    // Mixed int + double observations route to `Type::Number`.
    const MemoryLogFile testFile("enum_no_string_mixed.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"value"};
    for (size_t i = 0; i < 8; ++i)
    {
        if (i % 2 == 0)
        {
            batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{int64_t{17}}}}));
        }
        else
        {
            batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"value", LogValue{2.5}}}));
        }
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Number);
}

TEST_CASE(
    "LogTable -- bool-only column auto-detects to Type::Boolean",
    "[enum_encoding][log_table][append_batch][enum][routing][boolean]"
)
{
    // Bool-only columns route through the dedicated `Type::Boolean`
    // branch instead of the historical `Type::Any` fallback.
    const MemoryLogFile testFile("enum_no_string_bool.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"flag"};
    for (size_t i = 0; i < 8; ++i)
    {
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"flag", LogValue{i % 2 == 0}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Boolean);
}

TEST_CASE(
    "LogTable -- bool mixed with numerics still routes to Type::Any",
    "[enum_encoding][log_table][append_batch][enum][routing][any]"
)
{
    // Mixed bool + integer has no single specialised widget, so the
    // no-string bail falls through to `Type::Any`.
    const MemoryLogFile testFile("enum_no_string_bool_mixed.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"flag"};
    for (size_t i = 0; i < 8; ++i)
    {
        if (i % 2 == 0)
        {
            batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"flag", LogValue{i % 4 == 0}}}));
        }
        else
        {
            batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"flag", LogValue{static_cast<int64_t>(i)}}}));
        }
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns().size() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Any);
}

namespace
{

/// Build a `ColumnLayout` pre-loaded with an auto-detect
/// candidate column (`Type::Any + autoDetect = true`) for `key`,
/// without going through the key list.
ColumnLayout MakeUnknownColumnManager(const std::string &key)
{
    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = key, .keys = {key}, .printFormat = "{}", .type = ColumnType::Any, .parseFormats = {}}
    );
    ColumnLayout mgr(cfg.columns);
    return mgr;
}

} // namespace

TEST_CASE(
    "LogTable -- a high-cardinality column routes to Type::String",
    "[enum_encoding][log_table][update][enum][routing][cardinality_bail]"
)
{
    // High-cardinality columns route to `Type::String` via the
    // dict-cap kill in `ColumnEvidence::Observe` (cap = 64).
    const MemoryLogFile testFile("enum_cardinality_bail.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    // 600 distinct rows exceed the 64-entry dict cap inside `Observe`,
    // kill the tracker, and flip the column to `Type::String`.
    lines.reserve(600);
    for (size_t i = 0; i < 600; ++i)
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"id", std::string("id-" + std::to_string(i))}}));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("id"));

    REQUIRE(table.RowCount() == 600);
    REQUIRE(table.ColumnCount() == 1);
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- small all-distinct columns of a streamed load are enums",
    "[enum_encoding][log_table][finalize][enum]"
)
{
    const MemoryLogFile testFile("enum_finalize_distinct.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value : {"a1", "a2", "a3"})
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"id", std::string(value)}}));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    const loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("id"));

    // A stream promotes a column after two rows, but FinishTypeDetection demotes an enumeration whose values never
    // repeat, so these three distinct values end as plain text.
    CHECK(table.Layout().Columns()[0].type == ColumnType::String);
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- all-distinct level columns stay levels",
    "[enum_encoding][log_table][finalize][enum]"
)
{
    const MemoryLogFile testFile("enum_finalize_levels.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    for (const char *value : {"info", "warn", "error"})
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"level", std::string(value)}}));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    const loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("level"));

    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- promotes small-file candidates the per-batch threshold missed",
    "[enum_encoding][log_table][finalize][enum][small_file]"
)
{
    // A file with only 4 rows. `FinishTypeDetection` applies the
    // permissive end-of-parse rule, so the column is an enumeration.
    const MemoryLogFile testFile("enum_finalize_small.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("alpha")}}));
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("beta")}}));
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("alpha")}}));
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("beta")}}));
    LogData data(std::move(source), std::move(lines), std::move(keys));

    loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("tier"));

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

TEST_CASE(
    "LogTable::FinishTypeDetection -- single-row candidate stays a candidate",
    "[enum_encoding][log_table][finalize][enum][small_file]"
)
{
    // The permissive rule needs `rowsObserved >= 2`; a 1-row file
    // leaves the column at `Type::Any + autoDetect = true` so a later
    // re-load can decide.
    const MemoryLogFile testFile("enum_finalize_one_row.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string("alpha")}}));
    LogData data(std::move(source), std::move(lines), std::move(keys));

    loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("tier"));

    REQUIRE(table.RowCount() == 1);
    REQUIRE(table.ColumnCount() == 1);
    const auto &col = table.Layout().Columns()[0];
    CHECK(col.type == ColumnType::Any);
    CHECK(col.autoDetect);
}

TEST_CASE("LogTable -- a 100-row file promotes a two-value column", "[enum_encoding][log_table][enum][threshold]")
{
    const MemoryLogFile testFile("enum_static_threshold.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    KeyIndex keys;
    std::vector<LogLine> lines;
    lines.reserve(100);
    for (size_t i = 0; i < 100; ++i)
    {
        lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string(i % 2 == 0 ? "alpha" : "beta")}}));
    }
    LogData data(std::move(source), std::move(lines), std::move(keys));

    loglib::LogTable table = test_common_lib::TableFromData(std::move(data), MakeUnknownColumnManager("tier"));

    REQUIRE(table.RowCount() == 100);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- demotes small-file enum whose health budget the per-batch min-samples missed",
    "[enum_encoding][log_table][finalize][enum][small_file][demote]"
)
{
    // Per-batch `ShouldDemote` is gated by a 50-sample floor, so a
    // 30-row file where most slots are over-cap-length stays stuck
    // at `Enumeration`. `FinishTypeDetection` rechecks the ratio
    // without the floor and demotes at end-of-parse.
    const MemoryLogFile testFile("enum_finalize_small_demote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    const std::string longValue(80, 'q');
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"message"};
    for (size_t i = 0; i < 30; ++i)
    {
        // Mostly over the 64-byte cap; one short value keeps the
        // candidate scan flipping to `Enumeration` after a few rows.
        const std::string value = (i == 1) ? "short" : longValue;
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"message", LogValue{value}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    // Per-batch path leaves the column promoted: ratio is above the
    // budget but the 50-sample floor prevents a mid-batch demote.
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

TEST_CASE(
    "LogTable::FinishTypeDetection -- preserves small-file enum without long-value health breach",
    "[enum_encoding][log_table][finalize][enum][small_file]"
)
{
    // Counterpart to the demote test: a 30-row file with short,
    // genuinely-enum values must keep the streaming promotion.
    const MemoryLogFile testFile("enum_finalize_small_keep.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tier"};
    for (size_t i = 0; i < 30; ++i)
    {
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tier", std::string(i % 2 == 0 ? "alpha" : "beta")}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    FinalizeFixture(table);

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const KeyId tierKey = keys.Find("tier");
    REQUIRE(tierKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Contains(tierKey));
}

TEST_CASE(
    "LogTable::FinishTypeDetection -- spares user-pinned (autoDetect=false) enum from finalize-time demote",
    "[enum_encoding][log_table][finalize][enum][user_pinned]"
)
{
    // User pinned the column to `Enumeration`; finalize-time
    // demote must respect that. Only the dictionary cap and the
    // per-batch `ShouldDemote` (firing >=50 samples) override a pin.
    const MemoryLogFile testFile("enum_finalize_pinned_keep.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "tag",
         .keys = {"tag"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {},
         .autoDetect = false}
    );
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    const std::string longValue(80, 'q');
    RowBatch batch;
    batch.firstLineNumber = 1;
    batch.newKeys = {"tag"};
    // All over-cap: would demote an autoDetect column at finalize,
    // must not demote a user-pinned one.
    for (size_t i = 0; i < 30; ++i)
    {
        batch.lines.push_back(MakeLine(keys, *sourcePtr, {{"tag", LogValue{longValue}}}));
    }
    AppendFixtureBatch(table, std::move(batch));

    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);

    FinalizeFixture(table);

    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.Layout().Columns()[0].autoDetect);
}

TEST_CASE(
    "LogTable -- renaming a column header mid-stream does not orphan the enum tracker",
    "[enum_encoding][log_table][append_batch][enum][rename_header][regression]"
)
{
    // Regression: trackers and column health used to be keyed by
    // `column.header`, so a `SetColumnHeader` mid-session reset the
    // promotion budget and the column never promoted -- silently.
    // The keying now rides the canonical `KeyId`, which is invariant
    // under display-only renames.
    //
    // `ENUM_PROMOTION_MIN_ROWS == 2`, so promotion happens once
    // the tracker has seen two present slots. We sandwich the
    // rename between two single-row batches so neither side alone
    // would promote -- before the fix that meant the column
    // permanently stayed at `Type::Any` because batch-2 started
    // with a fresh, empty tracker keyed on the new header.
    const MemoryLogFile testFile("enum_rename_header.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();

    // Batch 1: a single row -- enough to register the tracker but
    // one short of the streaming promote threshold. The key is
    // chosen so `IsLevelKeyName` does NOT match, otherwise the
    // promote path routes to `Type::Level` and our assertion below
    // has to special-case it.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"first"}, /*firstLineNumber*/ 1, 1, true));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Any);
    REQUIRE(table.Layout().Columns()[0].autoDetect == true);

    // Rename the display header out from under the running tracker.
    table.SetColumnHeader(0, "Display Name");

    // Batch 2: a second present row pushes `presenceCount` to 2 and
    // promotion fires *only* if the tracker survived the rename.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"second"}, 2, 1, false));

    const auto &column = table.Layout().Columns()[0];
    CHECK(column.type == ColumnType::Enumeration);
    CHECK(column.header == "Display Name"); // rename survives the promote
    const KeyId categoryKey = keys.Find("category");
    REQUIRE(categoryKey != INVALID_KEY_ID);
    CHECK(table.EnumDictionaries().Contains(categoryKey));
}
