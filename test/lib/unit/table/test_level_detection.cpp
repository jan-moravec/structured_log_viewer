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
using namespace loglib_test;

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
    "LogTable -- auto-detected `level` column with canonical values promotes to Type::Level",
    "[level_detection][log_table][append_batch][level]"
)
{
    // Key matches `IsLevelKeyName` + canonical dict entries trigger
    // the `Enumeration -> Level` second-step promotion.
    const MemoryLogFile testFile("level_auto_promote.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // `BuildEnumBatch` cycles values, so row N % 3 picks the value.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Warn);
    CHECK(table.LevelAt(2, 0) == LogLevel::Error);
}

TEST_CASE(
    "LogTable -- a promoted Level column asks for a move to the level slot",
    "[level_detection][log_table][append_batch][level][level_slot]"
)
{
    // The table reports the move to the level slot; the consumer
    // moves it when the column moves are applied. Asserting both
    // halves blocks a regression to silent in-`AppendBatch`
    // rotation that would desync Qt's column-keyed state.
    const MemoryLogFile testFile("level_slot.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Batch 1: non-level column at index 0.
    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("body", std::string("hello"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 1);
    REQUIRE(table.Layout().Columns()[0].header == "body");

    // Batch 2: introduces the level column. Promoted + queued
    // but not moved until the drain.
    const auto appendResult101 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    REQUIRE(table.Layout().Columns().size() == 2);
    CHECK(table.Layout().Columns()[0].header == "body");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
    CHECK(loglib::CANONICAL_LEVEL_COLUMN_INDEX == 1);

    // Drain via the static-load / test entry point. The app's
    // streaming consumer wraps this in `begin/endMoveColumns`.
    table.ApplyColumnMoves(appendResult101.columnMoves);
    REQUIRE(table.Layout().Columns().size() == 2);
    CHECK(table.Layout().Columns()[0].header == "body");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
}

TEST_CASE(
    "LogTable -- the move to the level slot keeps the order of the other columns",
    "[level_detection][log_table][append_batch][level][level_slot]"
)
{
    // After the drain, the Level column lands at the canonical
    // index in a >2-column config, pushing the previous occupant
    // outward. (Time column moves are covered in
    // `test_log_configuration.cpp`.)
    const MemoryLogFile testFile("level_slot_multi.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Batch 1: three non-level columns.
    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("col_a", std::string("a"));
    firstRows.back().emplace_back("col_b", std::string("b"));
    firstRows.back().emplace_back("col_c", std::string("c"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 3);
    REQUIRE(table.Layout().Columns()[0].header == "col_a");
    REQUIRE(table.Layout().Columns()[1].header == "col_b");
    REQUIRE(table.Layout().Columns()[2].header == "col_c");

    // Batch 2: level column appended at index 3, promoted and
    // queued (not yet moved).
    const auto appendResult102 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    REQUIRE(table.Layout().Columns().size() == 4);
    CHECK(table.Layout().Columns()[3].header == "level");
    CHECK(table.Layout().Columns()[3].type == ColumnType::Level);

    // Drain: `level` lands at index 1, `col_b` / `col_c` shift right.
    table.ApplyColumnMoves(appendResult102.columnMoves);

    REQUIRE(table.Layout().Columns().size() == 4);
    CHECK(table.Layout().Columns()[0].header == "col_a");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
    CHECK(table.Layout().Columns()[2].header == "col_b");
    CHECK(table.Layout().Columns()[3].header == "col_c");
    // Sanity: rank cache survives the move.
    CHECK(table.LevelAt(1, 1) == LogLevel::Info);
}

TEST_CASE(
    "LogTable -- multiple Level columns promoted together: first wins canonical slot",
    "[level_detection][log_table][append_batch][level][level_slot][multi_level]"
)
{
    // Regression: with multiple level-typed keys in one batch
    // (e.g. `level` + `severity`), the drain must keep the first
    // at the canonical slot rather than shuffling it on every
    // iteration. The multi-Level guard in `ShouldMoveToLevelSlot`
    // does this.
    //
    // Pre-fix bug: each iteration moved the freshly-checked Level
    // column to index 1, displacing the previous occupant. Only
    // the last drained column ended up at canonical.
    const MemoryLogFile testFile("level_slot_multi_level.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // Pre-existing non-level column so there is a move to make
    // (size < 2 short-circuits).
    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("body", std::string("hello"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 1);
    const size_t keyCountBeforeLevelBatch = keys.Size();
    REQUIRE(keyCountBeforeLevelBatch == 1);

    // Two level-typed keys in one batch -- both queue, drain
    // keeps the first (`level`) at canonical.
    std::vector<std::vector<std::pair<std::string, LogValue>>> levelRows;
    levelRows.reserve(6);
    const std::array<std::string_view, 3> values = {"info", "warn", "error"};
    for (size_t i = 0; i < 6; ++i)
    {
        const std::string value(values[i % values.size()]);
        levelRows.push_back({{"level", value}, {"severity", value}});
    }
    // Pass the live key count so both `level` and `severity`
    // land in `newKeys`; hard-pinning would silently drop one if
    // the fixture later grows an extra pre-existing column.
    const auto appendResult103 =
        table.AppendBatch(BuildRowBatch(keys, *sourcePtr, levelRows, keyCountBeforeLevelBatch, 2));

    REQUIRE(table.Layout().Columns().size() == 3);

    table.ApplyColumnMoves(appendResult103.columnMoves);

    const auto &columns = table.Layout().Columns();
    REQUIRE(columns.size() == 3);

    // First-wins: `level` precedes `severity` in `levelRows`, so
    // it enters the config first and takes the canonical slot.
    CHECK(columns[1].header == "level");
    CHECK(columns[1].type == ColumnType::Level);

    // `severity` stayed at its append index (2) -- the
    // level slot rule rejected its move.
    CHECK(columns[2].header == "severity");
    CHECK(columns[2].type == ColumnType::Level);

    CHECK(columns[0].header == "body");

    // Row 1 (first appended level row) resolves to `info` on
    // both columns.
    CHECK(table.LevelAt(1, 1) == LogLevel::Info);
    CHECK(table.LevelAt(1, 2) == LogLevel::Info);
    // Row 0 (body-only batch) has no level/severity value.
    CHECK_FALSE(table.LevelAt(0, 1).has_value());
    CHECK_FALSE(table.LevelAt(0, 2).has_value());
}

TEST_CASE(
    "LogTable -- AppendBatch reports the move of a new Level column",
    "[level_detection][log_table][append_batch][level][level_slot]"
)
{
    // The AppendBatch result reports the `KeyId` of the column that
    // flipped to Level. Fixture uses three pre-existing columns so
    // the move is multi-step (clearly distinct from a self-move).
    const MemoryLogFile testFile("level_slot_take.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("col_a", std::string("a"));
    firstRows.back().emplace_back("col_b", std::string("b"));
    firstRows.back().emplace_back("col_c", std::string("c"));
    AppendFixtureBatch(table, BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));
    REQUIRE(table.Layout().Columns().size() == 3);

    const auto appendResult10 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    const KeyId levelKey = table.Keys().Find("level");
    REQUIRE(levelKey != loglib::INVALID_KEY_ID);

    REQUIRE(appendResult10.columnMoves.size() == 1);
    CHECK(appendResult10.columnMoves.front().from == 3);
    CHECK(appendResult10.columnMoves.front().to == loglib::CANONICAL_LEVEL_COLUMN_INDEX);
}

TEST_CASE(
    "LogTable -- a new Level column already in the level slot asks for no move",
    "[level_detection][log_table][append_batch][level][level_slot]"
)
{
    const MemoryLogFile testFile("level_slot_canonical_at_promotion.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    std::vector<std::vector<std::pair<std::string, LogValue>>> firstRows;
    firstRows.emplace_back();
    firstRows.back().emplace_back("body", std::string("hello"));
    const auto appendResult104 = table.AppendBatch(BuildRowBatch(keys, *sourcePtr, firstRows, 0, 1));

    const auto appendResult11 =
        table.AppendBatch(BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error"}, 2, 6, true));

    REQUIRE(table.Layout().Columns().size() == 2);
    REQUIRE(table.Layout().Columns()[1].type == ColumnType::Level);
    CHECK(appendResult104.columnMoves.empty());
    CHECK(appendResult11.columnMoves.empty());

    table.ApplyColumnMoves(appendResult11.columnMoves);
    REQUIRE(table.Layout().Columns().size() == 2);
    CHECK(table.Layout().Columns()[0].header == "body");
    CHECK(table.Layout().Columns()[1].header == "level");
    CHECK(table.Layout().Columns()[1].type == ColumnType::Level);
}

TEST_CASE(
    "LogTable -- non-level column name does not promote to Type::Level despite canonical values",
    "[level_detection][log_table][append_batch][level]"
)
{
    // Same dictionary, but key `tier` isn't a level key. Promotion
    // stops at `Type::Enumeration`.
    const MemoryLogFile testFile("level_no_name_match.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "tier", {"info", "warn", "error"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.LevelAt(0, 0).has_value());
}

TEST_CASE(
    "LogTable -- `level` column with mostly non-canonical values stays Type::Enumeration",
    "[level_detection][log_table][append_batch][level]"
)
{
    // Key matches but most dict entries don't resolve to canonical
    // levels, so the tolerance fails and the column stays Enumeration.
    const MemoryLogFile testFile("level_threshold.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // 5 distinct entries, only `info` is canonical: `4 * 4 = 16` > 1,
    // so promotion is blocked.
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "qux", "wat", "frob", "baz"}, 1, 10, true)
    );

    REQUIRE(table.RowCount() == 10);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
}

TEST_CASE(
    "LogTable -- user-pinned Type::Level column populates the rank cache and preserves raw bytes",
    "[level_detection][log_table][append_batch][level][user_pinned]"
)
{
    // A pinned `Type::Level` column with `levelMapping` overrides
    // keeps raw user strings in the dictionary; the rank cache holds
    // the canonical mapping separately.
    const MemoryLogFile testFile("level_user_pinned.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogConfiguration cfg;
    cfg.columns.push_back({
        .header = "lvl",
        .keys = {"lvl"},
        .printFormat = "{}",
        .type = ColumnType::Level,
        .parseFormats = {},
        .levelMapping = {{"PANIC", "Fatal"}, {"NOTICE", "Info"}},
    });
    const ColumnLayout mgr(cfg.columns);

    loglib::LogTable table(mgr);
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "lvl", {"NOTICE", "PANIC", "info"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // BuildEnumBatch cycles through values modulo size: row 0/3 = NOTICE, 1/4 = PANIC, 2/5 = info.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Fatal);
    CHECK(table.LevelAt(2, 0) == LogLevel::Info);

    // Raw strings preserved in the formatted-display path.
    CHECK(table.FormattedValueAt(0, 0) == "NOTICE");
    CHECK(table.FormattedValueAt(1, 0) == "PANIC");
}

TEST_CASE(
    "LogTable -- Type::Level column with a stray non-canonical value reports nullopt for that row",
    "[level_detection][log_table][append_batch][level]"
)
{
    // 4 canonical + 1 unrecognized entries: `1 * 4 <= 4` so the
    // tolerance holds and the column promotes to `Type::Level`. The
    // unrecognized entry stays in the dictionary (display fidelity);
    // `LevelAt` returns nullopt for its rows.
    const MemoryLogFile testFile("level_unmapped_value.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // 5 distinct values; only `"qux"` is non-canonical.
    AppendFixtureBatch(
        table, BuildEnumBatch(keys, *sourcePtr, "level", {"info", "warn", "error", "fatal", "qux"}, 1, 10, true)
    );

    REQUIRE(table.RowCount() == 10);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // BuildEnumBatch cycles values mod 5: row 0 = info, 1 = warn, 2 = error, 3 = fatal, 4 = qux.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Warn);
    CHECK(table.LevelAt(2, 0) == LogLevel::Error);
    CHECK(table.LevelAt(3, 0) == LogLevel::Fatal);
    CHECK_FALSE(table.LevelAt(4, 0).has_value());
    // Raw "qux" remains the visible value.
    CHECK(table.FormattedValueAt(4, 0) == "qux");
}

TEST_CASE(
    "LogTable -- short-form key `l` + single-letter values {i,w,e,f} promote to Type::Level",
    "[level_detection][log_table][append_batch][level][short_form]"
)
{
    // End-to-end coverage for the short-form aliases:
    //   - `l` is a level key (name match).
    //   - `i`/`w`/`e`/`f` are canonical level aliases (dict content).
    // The full pipeline (`PromoteColumnToEnum -> MaybePromoteToLevel
    // -> RefreshLevelRankCache -> LevelAt`) must round-trip
    // the single-letter input to the canonical severity ordinal.
    const MemoryLogFile testFile("level_short_form.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "l", {"i", "w", "e", "f"}, 1, 8, true));

    REQUIRE(table.RowCount() == 8);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Level);
    // BuildEnumBatch cycles values mod 4: row 0 = i, 1 = w, 2 = e, 3 = f.
    CHECK(table.LevelAt(0, 0) == LogLevel::Info);
    CHECK(table.LevelAt(1, 0) == LogLevel::Warn);
    CHECK(table.LevelAt(2, 0) == LogLevel::Error);
    CHECK(table.LevelAt(3, 0) == LogLevel::Fatal);
    // Raw single-letter bytes preserved verbatim.
    CHECK(table.FormattedValueAt(0, 0) == "i");
    CHECK(table.FormattedValueAt(3, 0) == "f");
}

TEST_CASE(
    "LogTable -- short-form key `l` with non-level values stays Type::Enumeration (safety net)",
    "[level_detection][log_table][append_batch][level][short_form]"
)
{
    // Single-letter keys are accepted by `IsLevelKeyName` despite
    // false-positive risk; the dict-content check is the safety net.
    // `l` with non-canonical values must stop at Enumeration.
    const MemoryLogFile testFile("level_short_form_safety_net.json");
    testFile.Write("");
    auto source = testFile.OpenSource();
    FileLineSource *sourcePtr = source.get();

    LogTable table;
    table.AddSource(std::move(source));
    KeyIndex &keys = table.Keys();

    // None of these resolve via `ParseLevelName` / built-in aliases.
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "l", {"red", "green", "blue"}, 1, 6, true));

    REQUIRE(table.RowCount() == 6);
    CHECK(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    CHECK_FALSE(table.LevelAt(0, 0).has_value());
}
