#include <loglib_test/filters.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>
#include <loglib_test/tables.hpp>
#include <loglib_test/time_zones.hpp>

#include <loglib/config/column_layout.hpp>
#include <loglib/config/log_configuration.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/file_line_source.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/parse/parse_sink.hpp>
#include <loglib/query/internal/row_filter_cost.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace
{

/** A one-column enumeration table of rowCount rows that cycle through the distinct values. */
LogTable BuildEnumTable(const std::string &columnKey, const std::vector<std::string> &distinctValues, size_t rowCount)
{
    std::vector<LogValue> values;
    values.reserve(rowCount);
    for (size_t i = 0; i < rowCount; ++i)
    {
        values.emplace_back(distinctValues[i % distinctValues.size()]);
    }
    return SingleColumnTable(columnKey, ColumnType::Enumeration, values);
}

/** A one-column table whose cells stay strings, for the tests of the text fallback. */
LogTable BuildStringTable(const std::string &columnKey, const std::vector<std::string> &perRowValues)
{
    return SingleColumnTable(columnKey, ColumnType::Any, {perRowValues.begin(), perRowValues.end()});
}

/** A one-column time table from microseconds since the epoch. */
LogTable BuildTimeTable(const std::string &columnKey, const std::vector<int64_t> &microsSinceEpoch)
{
    std::vector<LogValue> values;
    values.reserve(microsSinceEpoch.size());
    for (const int64_t us : microsSinceEpoch)
    {
        values.emplace_back(TimeStamp{std::chrono::microseconds{us}});
    }
    return SingleColumnTable(columnKey, ColumnType::Time, values, "{:%FT%T}");
}

const EnumDictionary *FindDictionary(const LogTable &table, const std::string &columnKey)
{
    const KeyId keyId = table.Keys().Find(columnKey);
    if (keyId == INVALID_KEY_ID)
    {
        return nullptr;
    }
    return table.EnumDictionaries().Find(keyId);
}

std::vector<std::string_view> ToViews(const std::vector<std::string> &values)
{
    std::vector<std::string_view> views;
    views.reserve(values.size());
    for (const auto &v : values)
    {
        views.emplace_back(v);
    }
    return views;
}

} // namespace

TEST_CASE("EnumRowPredicate accepts rows whose value is in the selection", "[row_filter]")
{
    // The key is not a level key, so the column stays an enumeration.
    const std::vector<std::string> values = {"info", "warn", "error"};
    const LogTable table = BuildEnumTable("category", values, 12);
    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Enumeration);
    const EnumDictionary *dict = FindDictionary(table, "category");
    REQUIRE(dict != nullptr);

    const std::vector<std::string> selected = {"warn", "error"};
    const std::vector<std::string_view> selectedViews = ToViews(selected);
    const EnumRowPredicate predicate(0, selectedViews, dict);
    REQUIRE(predicate.IsFastPathArmed());

    // Rows cycle [info, warn, error, info, warn, error, ...].
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const std::string_view expected = values[row % values.size()];
        const bool selectedRow = expected != "info";
        INFO("row=" << row << " value=" << expected);
        CHECK(predicate.MatchesRow(table, row) == selectedRow);
    }
}

TEST_CASE("EnumRowPredicate rejects every row on an empty selection", "[row_filter]")
{
    const LogTable table = BuildEnumTable("level", {"info", "warn"}, 6);
    const EnumDictionary *dict = FindDictionary(table, "level");
    REQUIRE(dict != nullptr);

    const std::vector<std::string_view> empty;
    const EnumRowPredicate predicate(0, empty, dict);
    REQUIRE_FALSE(predicate.IsFastPathArmed());

    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK_FALSE(predicate.MatchesRow(table, row));
    }
}

TEST_CASE("EnumRowPredicate falls back to the string set when the column isn't promoted", "[row_filter]")
{
    const std::vector<std::string> values = {"alpha", "beta", "gamma", "alpha", "beta"};
    const LogTable table = BuildStringTable("label", values);
    REQUIRE(table.Layout().Columns()[0].type != ColumnType::Enumeration);

    const std::vector<std::string> selected = {"alpha", "gamma"};
    const std::vector<std::string_view> selectedViews = ToViews(selected);
    const EnumRowPredicate predicate(0, selectedViews, /*dictionary=*/nullptr);
    REQUIRE_FALSE(predicate.IsFastPathArmed());

    const std::array<bool, 5> expected = {true, false, true, true, false};
    for (size_t row = 0; row < expected.size(); ++row)
    {
        INFO("row=" << row);
        CHECK(predicate.MatchesRow(table, row) == expected[row]);
    }
}

TEST_CASE("EnumRowPredicate rejects out-of-range ids when the bitset is armed", "[row_filter]")
{
    // Every selected value is in the dictionary, so a value added later is surely not selected.
    LogTable table = BuildEnumTable("level", {"info", "warn"}, 4);
    const EnumDictionary *dict = FindDictionary(table, "level");
    REQUIRE(dict != nullptr);
    REQUIRE(dict->Size() == 2);

    const std::vector<std::string> selected = {"info"};
    const std::vector<std::string_view> selectedViews = ToViews(selected);
    const EnumRowPredicate predicate(0, selectedViews, dict);
    REQUIRE(predicate.IsFastPathArmed());

    // Append a batch whose value mints a new id past the bitset.
    KeyIndex &keys = table.Keys();
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();
    table.AddSource(std::move(source));
    RowBatch batch;
    batch.firstLineNumber = table.RowCount() + 1;
    batch.lines.push_back(MakeLine({{"level", std::string("debug")}}, keys, *sourcePtr));
    AppendFixtureBatch(table, std::move(batch));

    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Find(levelKey)->Size() == 3);

    const size_t newRow = table.RowCount() - 1;
    const auto newId = table.EnumValueIdAt(newRow, 0);
    REQUIRE(newId.has_value());
    REQUIRE(static_cast<size_t>(*newId) >= 2); // past the predicate's bitset

    // The predicate was built before debug existed, and it still rejects it.
    CHECK_FALSE(predicate.MatchesRow(table, newRow));

    // Pre-existing rows continue to match correctly.
    for (size_t row = 0; row < 4; ++row)
    {
        const bool isInfo = (row % 2 == 0);
        CHECK(predicate.MatchesRow(table, row) == isInfo);
    }
}

TEST_CASE(
    "EnumRowPredicate falls through to the string set for a stale predicate's unresolved selected value", "[row_filter]"
)
{
    // A selected value that the dictionary gets only after the predicate is built must still match, without the
    // predicate being rebuilt.
    LogTable table = BuildEnumTable("level", {"info"}, 2);
    const EnumDictionary *dict = FindDictionary(table, "level");
    REQUIRE(dict != nullptr);
    REQUIRE(dict->Size() == 1);

    // info is in the dictionary and debug is not yet.
    const std::vector<std::string> selected = {"info", "debug"};
    const std::vector<std::string_view> selectedViews = ToViews(selected);
    const EnumRowPredicate predicate(0, selectedViews, dict);
    REQUIRE(predicate.IsFastPathArmed());

    // The new row puts debug into the dictionary.
    KeyIndex &keys = table.Keys();
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();
    table.AddSource(std::move(source));
    RowBatch batch;
    batch.firstLineNumber = table.RowCount() + 1;
    batch.lines.push_back(MakeLine({{"level", std::string("debug")}}, keys, *sourcePtr));
    AppendFixtureBatch(table, std::move(batch));

    const KeyId levelKey = keys.Find("level");
    REQUIRE(levelKey != INVALID_KEY_ID);
    REQUIRE(table.EnumDictionaries().Find(levelKey)->Size() == 2);

    const size_t debugRow = table.RowCount() - 1;
    const auto debugId = table.EnumValueIdAt(debugRow, 0);
    REQUIRE(debugId.has_value());
    REQUIRE(static_cast<size_t>(*debugId) >= 1); // past the original bitset

    // String-set fallback contains "debug" -> match.
    CHECK(predicate.MatchesRow(table, debugRow));

    // The pre-existing "info" rows continue to match through the bitset.
    for (size_t row = 0; row < 2; ++row)
    {
        CHECK(predicate.MatchesRow(table, row));
    }
}

/**
 * The predicate has to copy the selected values, because the caller's strings may not live as long as it does. ASan
 * shows it when they do not.
 */
TEST_CASE("EnumRowPredicate does not retain references into the selection span", "[row_filter]")
{
    // One selected value is in the dictionary and one is not, so both ways of storing a selection are used.
    const LogTable table = BuildEnumTable("level", {"info", "warn"}, 4);
    const EnumDictionary *dict = FindDictionary(table, "level");
    REQUIRE(dict != nullptr);

    // The strings behind the views are overwritten after the predicate is built.
    auto buildPredicate = [&]() {
        std::vector<std::string> scratch = {"info", "completely_unrelated_label_that_does_not_exist"};
        const std::vector<std::string_view> views = ToViews(scratch);
        EnumRowPredicate built(0, views, dict);
        for (std::string &s : scratch)
        {
            std::ranges::fill(s, 'X');
        }
        return built;
    };
    const EnumRowPredicate predicate = buildPredicate();
    REQUIRE(predicate.IsFastPathArmed());

    // The rows alternate between info and warn.
    REQUIRE(table.RowCount() == 4);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const bool expected = (row % 2 == 0);
        INFO("row=" << row);
        CHECK(predicate.MatchesRow(table, row) == expected);
    }
}

TEST_CASE("A selection with duplicate values counts each value once", "[row_filter]")
{
    // Whether every selected value is known counts the distinct values, so a duplicate does not change how the
    // predicate treats later values.
    LogTable table = BuildEnumTable("level", {"info", "warn"}, 4);
    const EnumDictionary *dict = FindDictionary(table, "level");
    REQUIRE(dict != nullptr);
    REQUIRE(dict->Size() == 2);

    SECTION("duplicates of an unresolved value still trigger the string-set fallback")
    {
        // debug is unknown, and its later id must not be rejected.
        const std::vector<std::string> selected = {"info", "info", "debug"};
        const std::vector<std::string_view> selectedViews = ToViews(selected);
        const EnumRowPredicate predicate(0, selectedViews, dict);
        REQUIRE(predicate.IsFastPathArmed());

        KeyIndex &keys = table.Keys();
        auto source = MemorySource("");
        FileLineSource *sourcePtr = source.get();
        table.AddSource(std::move(source));
        RowBatch batch;
        batch.firstLineNumber = table.RowCount() + 1;
        batch.lines.push_back(MakeLine({{"level", std::string("debug")}}, keys, *sourcePtr));
        AppendFixtureBatch(table, std::move(batch));

        const size_t debugRow = table.RowCount() - 1;
        const auto debugId = table.EnumValueIdAt(debugRow, 0);
        REQUIRE(debugId.has_value());
        REQUIRE(static_cast<size_t>(*debugId) >= 2); // past the bitset

        // The new value is matched by its text.
        CHECK(predicate.MatchesRow(table, debugRow));
    }

    SECTION("duplicates of resolved values still register as fully resolved")
    {
        // Only info is selected, and it is known, so a later id is rejected.
        const std::vector<std::string> selected = {"info", "info"};
        const std::vector<std::string_view> selectedViews = ToViews(selected);
        const EnumRowPredicate predicate(0, selectedViews, dict);
        REQUIRE(predicate.IsFastPathArmed());

        KeyIndex &keys = table.Keys();
        auto source = MemorySource("");
        FileLineSource *sourcePtr = source.get();
        table.AddSource(std::move(source));
        RowBatch batch;
        batch.firstLineNumber = table.RowCount() + 1;
        batch.lines.push_back(MakeLine({{"level", std::string("debug")}}, keys, *sourcePtr));
        AppendFixtureBatch(table, std::move(batch));

        const size_t debugRow = table.RowCount() - 1;
        const auto debugId = table.EnumValueIdAt(debugRow, 0);
        REQUIRE(debugId.has_value());
        REQUIRE(static_cast<size_t>(*debugId) >= 2);

        // info is the only selected value, so debug is not selected.
        CHECK_FALSE(predicate.MatchesRow(table, debugRow));
    }
}

TEST_CASE("TimeRangeRowPredicate accepts the inclusive range and rejects outside", "[row_filter]")
{
    const std::vector<int64_t> times = {100, 200, 300, 400, 500};
    const LogTable table = BuildTimeTable("ts", times);

    const TimeRangeRowPredicate predicate(0, /*begin=*/200, /*end=*/400);
    const std::array<bool, 5> expected = {false, true, true, true, false};
    for (size_t row = 0; row < expected.size(); ++row)
    {
        INFO("row=" << row << " ts=" << times[row]);
        CHECK(predicate.MatchesRow(table, row) == expected[row]);
    }
}

TEST_CASE("TimeRangeRowPredicate rejects non-time columns", "[row_filter]")
{
    const LogTable table = BuildStringTable("label", {"alpha", "beta"});

    const TimeRangeRowPredicate predicate(0, /*begin=*/0, /*end=*/1'000'000);
    CHECK_FALSE(predicate.MatchesRow(table, 0));
    CHECK_FALSE(predicate.MatchesRow(table, 1));
}

TEST_CASE("TextRowPredicate forwards string slots to the callback", "[row_filter]")
{
    const std::vector<std::string> values = {"GET /a", "POST /b", "GET /c"};
    const LogTable table = BuildStringTable("path", values);

    int callCount = 0;
    const TextRowPredicate predicate(0, [&callCount](std::string_view bytes) {
        ++callCount;
        return bytes.starts_with("GET ");
    });
    CHECK(predicate.MatchesRow(table, 0));
    CHECK_FALSE(predicate.MatchesRow(table, 1));
    CHECK(predicate.MatchesRow(table, 2));
    CHECK(callCount == 3);
}

TEST_CASE("TextRowPredicate formats non-string slots via the column printFormat", "[row_filter]")
{
    InitializeTimezoneData();
    const LogTable table = BuildTimeTable("ts", {1'700'000'000'000'000});

    std::string captured;
    const TextRowPredicate predicate(0, [&captured](std::string_view bytes) {
        captured.assign(bytes);
        return !bytes.empty();
    });
    INFO("formatted=" << captured);
    CHECK(predicate.MatchesRow(table, 0));
    CHECK_FALSE(captured.empty());
}

namespace
{

/** A one-column table with one value for each row, for the numeric and boolean predicates. */
} // namespace

TEST_CASE("NumericRangeRowPredicate accepts inclusive bounded ranges", "[row_filter]")
{
    const std::vector<LogValue> values = {
        int64_t{-5}, int64_t{0}, int64_t{5}, int64_t{10}, int64_t{15}, std::monostate{}
    };
    const LogTable table = SingleColumnTable("n", ColumnType::Integer, values);

    const NumericRangeRowPredicate predicate(0, 0.0, 10.0);
    CHECK_FALSE(predicate.MatchesRow(table, 0)); // -5 < 0
    CHECK(predicate.MatchesRow(table, 1));       // 0
    CHECK(predicate.MatchesRow(table, 2));       // 5
    CHECK(predicate.MatchesRow(table, 3));       // 10
    CHECK_FALSE(predicate.MatchesRow(table, 4)); // 15 > 10
    CHECK_FALSE(predicate.MatchesRow(table, 5)); // monostate rejects
}

TEST_CASE("NumericRangeRowPredicate accepts a single-point range when min equals max", "[row_filter]")
{
    // A range whose ends are equal accepts that one value. The predicate does not check the order of the ends.
    const std::vector<LogValue> values = {int64_t{4}, int64_t{5}, int64_t{6}, 5.0};
    const LogTable table = SingleColumnTable("n", ColumnType::Number, values);

    const NumericRangeRowPredicate predicate(0, 5.0, 5.0);
    CHECK_FALSE(predicate.MatchesRow(table, 0)); // 4 != 5
    CHECK(predicate.MatchesRow(table, 1));       // int 5
    CHECK_FALSE(predicate.MatchesRow(table, 2)); // 6 != 5
    CHECK(predicate.MatchesRow(table, 3));       // double 5.0
}

TEST_CASE("NumericRangeRowPredicate handles unbounded sides", "[row_filter]")
{
    const std::vector<LogValue> values = {int64_t{-100}, int64_t{0}, int64_t{100}, int64_t{1000}};
    const LogTable table = SingleColumnTable("n", ColumnType::Integer, values);

    SECTION("unbounded min keeps everything <= max")
    {
        const NumericRangeRowPredicate predicate(0, std::nullopt, 100.0);
        CHECK(predicate.MatchesRow(table, 0));
        CHECK(predicate.MatchesRow(table, 1));
        CHECK(predicate.MatchesRow(table, 2));
        CHECK_FALSE(predicate.MatchesRow(table, 3));
    }

    SECTION("unbounded max keeps everything >= min")
    {
        const NumericRangeRowPredicate predicate(0, 0.0, std::nullopt);
        CHECK_FALSE(predicate.MatchesRow(table, 0));
        CHECK(predicate.MatchesRow(table, 1));
        CHECK(predicate.MatchesRow(table, 2));
        CHECK(predicate.MatchesRow(table, 3));
    }

    SECTION("both sides unbounded keeps every numeric slot")
    {
        const NumericRangeRowPredicate predicate(0, std::nullopt, std::nullopt);
        CHECK(predicate.MatchesRow(table, 0));
        CHECK(predicate.MatchesRow(table, 1));
        CHECK(predicate.MatchesRow(table, 2));
        CHECK(predicate.MatchesRow(table, 3));
    }
}

TEST_CASE("NumericRangeRowPredicate matches int / uint / double slots", "[row_filter]")
{
    const std::vector<LogValue> values = {
        int64_t{1}, uint64_t{2}, 3.5, std::numeric_limits<double>::quiet_NaN(), std::string("not-a-number")
    };
    const LogTable table = SingleColumnTable("n", ColumnType::Number, values);

    const NumericRangeRowPredicate predicate(0, 1.0, 4.0);
    CHECK(predicate.MatchesRow(table, 0));       // int 1
    CHECK(predicate.MatchesRow(table, 1));       // uint 2
    CHECK(predicate.MatchesRow(table, 2));       // double 3.5
    CHECK_FALSE(predicate.MatchesRow(table, 3)); // NaN slot rejects
    CHECK_FALSE(predicate.MatchesRow(table, 4)); // wrong-type slot rejects
}

TEST_CASE("NumericRangeRowPredicate treats NaN bounds as unbounded", "[row_filter]")
{
    const std::vector<LogValue> values = {int64_t{-50}, int64_t{0}, int64_t{50}};
    const LogTable table = SingleColumnTable("n", ColumnType::Integer, values);

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const NumericRangeRowPredicate predicate(0, nan, nan);
    // NaN bounds collapse to "unbounded", so every numeric row passes.
    CHECK(predicate.MatchesRow(table, 0));
    CHECK(predicate.MatchesRow(table, 1));
    CHECK(predicate.MatchesRow(table, 2));
}

TEST_CASE("TimeRangeRowPredicate rejects uint64_t slots above int64_t::max", "[row_filter]")
{
    // The bounds are signed, so an unsigned value past their range never matches.
    const std::vector<LogValue> values = {
        uint64_t{500},                                                   // in range
        static_cast<uint64_t>(std::numeric_limits<int64_t>::max()),      // boundary
        static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1U, // just past
        std::numeric_limits<uint64_t>::max()                             // far past
    };
    const LogTable table = SingleColumnTable("ts", ColumnType::Time, values);

    const TimeRangeRowPredicate predicate(0, /*begin=*/0, /*end=*/std::numeric_limits<int64_t>::max());
    CHECK(predicate.MatchesRow(table, 0));
    CHECK(predicate.MatchesRow(table, 1));
    CHECK_FALSE(predicate.MatchesRow(table, 2));
    CHECK_FALSE(predicate.MatchesRow(table, 3));
}

TEST_CASE("BoolRowPredicate selects by side", "[row_filter]")
{
    const std::vector<LogValue> values = {true, false, true, false, std::monostate{}};
    const LogTable table = SingleColumnTable("flag", ColumnType::Boolean, values);

    SECTION("only true")
    {
        const BoolRowPredicate predicate(0, /*includeTrue=*/true, /*includeFalse=*/false);
        CHECK(predicate.MatchesRow(table, 0));
        CHECK_FALSE(predicate.MatchesRow(table, 1));
        CHECK(predicate.MatchesRow(table, 2));
        CHECK_FALSE(predicate.MatchesRow(table, 3));
        CHECK_FALSE(predicate.MatchesRow(table, 4));
    }

    SECTION("only false")
    {
        const BoolRowPredicate predicate(0, /*includeTrue=*/false, /*includeFalse=*/true);
        CHECK_FALSE(predicate.MatchesRow(table, 0));
        CHECK(predicate.MatchesRow(table, 1));
        CHECK_FALSE(predicate.MatchesRow(table, 2));
        CHECK(predicate.MatchesRow(table, 3));
        CHECK_FALSE(predicate.MatchesRow(table, 4));
    }

    SECTION("both selected accepts every bool")
    {
        const BoolRowPredicate predicate(0, /*includeTrue=*/true, /*includeFalse=*/true);
        CHECK(predicate.MatchesRow(table, 0));
        CHECK(predicate.MatchesRow(table, 1));
        CHECK(predicate.MatchesRow(table, 2));
        CHECK(predicate.MatchesRow(table, 3));
        CHECK_FALSE(predicate.MatchesRow(table, 4)); // monostate still rejects
    }

    SECTION("neither selected rejects every row")
    {
        const BoolRowPredicate predicate(0, /*includeTrue=*/false, /*includeFalse=*/false);
        for (size_t row = 0; row < 5; ++row)
        {
            CHECK_FALSE(predicate.MatchesRow(table, row));
        }
    }
}

TEST_CASE("EnumRowPredicate reused for Type::Level columns matches expanded dictionary entries", "[row_filter]")
{
    // The application shows canonical level names and selects the dictionary values that have those levels.
    const std::vector<LogValue> rowValues = {
        std::string("info"),
        std::string("WARN"),
        std::string("error"),
        std::string("qux"),
        std::string("Warning"),
    };
    const LogTable table = SingleColumnTable("level", ColumnType::Level, rowValues);

    REQUIRE(table.Layout().Columns()[0].type == ColumnType::Level);
    const auto *ranks = table.LevelRankCache(0);
    REQUIRE(ranks != nullptr);
    const auto &registry = table.EnumDictionaries();
    const KeyId kid = table.Keys().Find("level");
    REQUIRE(kid != INVALID_KEY_ID);
    const EnumDictionary *dict = registry.Find(kid);
    REQUIRE(dict != nullptr);

    // The raw values of the selected levels, taken from the rank cache.
    auto expandSelection = [&](std::initializer_list<LogLevel> selectedLevels) {
        std::vector<std::string> expanded;
        for (size_t valueId = 0; valueId < ranks->size(); ++valueId)
        {
            for (const LogLevel level : selectedLevels)
            {
                if ((*ranks)[valueId] == level)
                {
                    expanded.emplace_back(dict->Resolve(static_cast<EnumValueId>(valueId)));
                    break;
                }
            }
        }
        return expanded;
    };

    {
        const auto expanded = expandSelection({LogLevel::Warn});
        std::vector<std::string_view> selectedViews;
        selectedViews.reserve(expanded.size());
        for (const auto &s : expanded)
        {
            selectedViews.emplace_back(s);
        }
        const EnumRowPredicate predicate(0, std::span<const std::string_view>(selectedViews), dict);
        CHECK_FALSE(predicate.MatchesRow(table, 0)); // info
        CHECK(predicate.MatchesRow(table, 1));       // WARN
        CHECK_FALSE(predicate.MatchesRow(table, 2)); // error
        CHECK_FALSE(predicate.MatchesRow(table, 3)); // qux
        CHECK(predicate.MatchesRow(table, 4));       // Warning -> Warn alias
    }

    {
        const auto expanded = expandSelection({LogLevel::Info, LogLevel::Error});
        std::vector<std::string_view> selectedViews;
        selectedViews.reserve(expanded.size());
        for (const auto &s : expanded)
        {
            selectedViews.emplace_back(s);
        }
        const EnumRowPredicate predicate(0, std::span<const std::string_view>(selectedViews), dict);
        CHECK(predicate.MatchesRow(table, 0));       // info
        CHECK_FALSE(predicate.MatchesRow(table, 1)); // WARN
        CHECK(predicate.MatchesRow(table, 2));       // error
        CHECK_FALSE(predicate.MatchesRow(table, 3)); // qux
        CHECK_FALSE(predicate.MatchesRow(table, 4)); // Warning
    }
}

TEST_CASE("EnumRowPredicate accepts a new spelling of a selected level without a rebuild", "[row_filter]")
{
    const std::vector<LogValue> rowValues = {std::string("info"), std::string("error"), std::string("ERROR")};
    const LogTable table = SingleColumnTable("level", ColumnType::Level, rowValues);

    // This dictionary ends before ERROR, as if the predicate had been built before that row arrived.
    EnumDictionary earlier;
    (void)earlier.Insert("info");
    (void)earlier.Insert("error");
    const EnumRowPredicate predicate(0, {}, &earlier, LevelSelection{.levels = {LogLevel::Error}, .levelMapping = {}});
    CHECK(predicate.IsFastPathArmed());
    CHECK_FALSE(predicate.MatchesRow(table, 0));
    CHECK(predicate.MatchesRow(table, 1));
    CHECK(predicate.MatchesRow(table, 2));
}

/** The meaning of compiled expressions: the evaluation of one row and the parallel walk over all rows. */

namespace
{

CompiledFilterExpression MakeCompiledAnd(std::vector<CompiledFilterExpression> children)
{
    CompiledFilterExpression expr;
    CompiledFilterExpression::And andNode;
    andNode.children = std::move(children);
    expr.node = std::move(andNode);
    return expr;
}

CompiledFilterExpression MakeCompiledOr(std::vector<CompiledFilterExpression> children)
{
    CompiledFilterExpression expr;
    CompiledFilterExpression::Or orNode;
    orNode.children = std::move(children);
    expr.node = std::move(orNode);
    return expr;
}

CompiledFilterExpression MakeCompiledNot(CompiledFilterExpression child)
{
    CompiledFilterExpression expr;
    expr.node = CompiledFilterExpression::Not{std::move(child)};
    return expr;
}

} // namespace

TEST_CASE("The default expression matches every row", "[row_filter]")
{
    const LogTable table = BuildEnumTable("category", {"a", "b"}, 4);

    const CompiledFilterExpression matchAll;
    REQUIRE(AcceptsEverything(matchAll));
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(EvaluateExpression(matchAll, table, row));
    }
}

TEST_CASE("An empty OR rejects every row", "[row_filter]")
{
    const LogTable table = BuildEnumTable("category", {"a", "b"}, 4);

    const CompiledFilterExpression emptyOr = MakeCompiledOr({});
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK_FALSE(EvaluateExpression(emptyOr, table, row));
    }
}

TEST_CASE("A NOT without a child matches every row", "[row_filter]")
{
    // The compiler always gives a NOT a child. A NOT without one negates nothing and matches every row.
    const LogTable table = BuildEnumTable("category", {"a", "b"}, 4);

    CompiledFilterExpression emptyNot;
    emptyNot.node = CompiledFilterExpression::Not{};
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        CHECK(EvaluateExpression(emptyNot, table, row));
    }
}

TEST_CASE("An AND stops at the first child that rejects a row", "[row_filter]")
{
    // Two enumeration columns. A row is accepted when category is a and region is x.
    auto source = IndexedMemorySource("");
    FileLineSource *sourcePtr = source.get();
    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "category",
         .keys = {"category"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    cfg.columns.push_back(
        {.header = "region",
         .keys = {"region"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);
    LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    // 4 rows: (a,x) (a,y) (b,x) (b,y). Only row 0 satisfies both leaves.
    batch.lines.push_back(MakeLine({{"category", std::string("a")}, {"region", std::string("x")}}, keys, *sourcePtr));
    batch.lines.push_back(MakeLine({{"category", std::string("a")}, {"region", std::string("y")}}, keys, *sourcePtr));
    batch.lines.push_back(MakeLine({{"category", std::string("b")}, {"region", std::string("x")}}, keys, *sourcePtr));
    batch.lines.push_back(MakeLine({{"category", std::string("b")}, {"region", std::string("y")}}, keys, *sourcePtr));
    batch.newKeys.emplace_back("category");
    batch.newKeys.emplace_back("region");
    AppendFixtureBatch(table, std::move(batch));

    std::vector<CompiledFilterExpression> children;
    children.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    children.push_back(CompiledEnumLeaf(table, 1, {"x"}));
    const CompiledFilterExpression andExpr = MakeCompiledAnd(std::move(children));

    CHECK(EvaluateExpression(andExpr, table, 0));       // a,x
    CHECK_FALSE(EvaluateExpression(andExpr, table, 1)); // a,y (region rejects)
    CHECK_FALSE(EvaluateExpression(andExpr, table, 2)); // b,x (category rejects)
    CHECK_FALSE(EvaluateExpression(andExpr, table, 3)); // b,y (both reject)
}

TEST_CASE("An OR stops at the first child that accepts a row", "[row_filter]")
{
    const LogTable table = BuildEnumTable("category", {"a", "b", "c", "d"}, 12);

    std::vector<CompiledFilterExpression> children;
    children.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    children.push_back(CompiledEnumLeaf(table, 0, {"c"}));
    const CompiledFilterExpression orExpr = MakeCompiledOr(std::move(children));

    // Rows cycle [a, b, c, d, a, b, c, d, ...]; OR accepts a and c.
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const auto value = row % 4;
        const bool expected = (value == 0 || value == 2);
        INFO("row=" << row);
        CHECK(EvaluateExpression(orExpr, table, row) == expected);
    }
}

TEST_CASE("NOT inverts its child", "[row_filter]")
{
    const LogTable table = BuildEnumTable("category", {"a", "b", "c"}, 9);

    const CompiledFilterExpression notExpr = MakeCompiledNot(CompiledEnumLeaf(table, 0, {"a"}));

    // NOT(category=a) accepts b and c.
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const bool isA = (row % 3 == 0);
        INFO("row=" << row);
        CHECK(EvaluateExpression(notExpr, table, row) == !isA);
    }
}

TEST_CASE("A filter of the form (A OR B) AND NOT C accepts the right rows", "[row_filter]")
{
    // Same 2-column shape as the AND short-circuit test above.
    auto source = IndexedMemorySource("");
    FileLineSource *sourcePtr = source.get();
    LogConfiguration cfg;
    cfg.columns.push_back(
        {.header = "category",
         .keys = {"category"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    cfg.columns.push_back(
        {.header = "region",
         .keys = {"region"},
         .printFormat = "{}",
         .type = ColumnType::Enumeration,
         .parseFormats = {}}
    );
    const ColumnLayout mgr(cfg.columns);
    LogTable table(mgr);
    table.AddSource(std::move(source));

    KeyIndex &keys = table.Keys();
    RowBatch batch;
    batch.firstLineNumber = 1;
    // (a,x), (a,y), (b,x), (b,y), (c,x), (c,y).
    for (const auto *cat : {"a", "b", "c"})
    {
        for (const auto *reg : {"x", "y"})
        {
            batch.lines.push_back(
                MakeLine({{"category", std::string(cat)}, {"region", std::string(reg)}}, keys, *sourcePtr)
            );
        }
    }
    batch.newKeys.emplace_back("category");
    batch.newKeys.emplace_back("region");
    AppendFixtureBatch(table, std::move(batch));

    // (category in {a,b}) AND NOT(region=y)
    std::vector<CompiledFilterExpression> orChildren;
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"b"}));
    std::vector<CompiledFilterExpression> andChildren;
    andChildren.push_back(MakeCompiledOr(std::move(orChildren)));
    andChildren.push_back(MakeCompiledNot(CompiledEnumLeaf(table, 1, {"y"})));
    const CompiledFilterExpression expr = MakeCompiledAnd(std::move(andChildren));

    CHECK(EvaluateExpression(expr, table, 0));       // (a,x)
    CHECK_FALSE(EvaluateExpression(expr, table, 1)); // (a,y) - NOT y rejects
    CHECK(EvaluateExpression(expr, table, 2));       // (b,x)
    CHECK_FALSE(EvaluateExpression(expr, table, 3)); // (b,y)
    CHECK_FALSE(EvaluateExpression(expr, table, 4)); // (c,x) - c not in {a,b}
    CHECK_FALSE(EvaluateExpression(expr, table, 5)); // (c,y)
}

TEST_CASE("FilterAcceptedRows agrees with a sequential evaluation", "[row_filter]")
{
    const LogTable table = BuildEnumTable("category", {"a", "b", "c"}, 2'000);

    std::vector<CompiledFilterExpression> orChildren;
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"c"}));
    const CompiledFilterExpression expr = MakeCompiledOr(std::move(orChildren));

    const std::vector<size_t> parallel = FilterAcceptedRows(table, expr);

    std::vector<size_t> sequential;
    sequential.reserve(table.RowCount() / 2);
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        if (EvaluateExpression(expr, table, row))
        {
            sequential.push_back(row);
        }
    }
    CHECK(parallel == sequential);
}

TEST_CASE("The bitset path agrees with the row by row path on a complex tree", "[row_filter]")
{
    // Four leaves over many rows with an OR and a NOT take the bitset path. The five values repeat in turn, so the four
    // selected ones leave out only e, and the NOT then takes out a.
    const LogTable table = BuildEnumTable("category", {"a", "b", "c", "d", "e"}, 4'000);

    std::vector<CompiledFilterExpression> orChildren;
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"b"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"c"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"d"}));

    std::vector<CompiledFilterExpression> andChildren;
    andChildren.push_back(MakeCompiledOr(std::move(orChildren)));
    andChildren.push_back(MakeCompiledNot(CompiledEnumLeaf(table, 0, {"a"})));
    const CompiledFilterExpression expr = MakeCompiledAnd(std::move(andChildren));

    // The result is compared with a plain loop over the rows.
    const std::vector<size_t> parallel = FilterAcceptedRows(table, expr);

    std::vector<size_t> sequential;
    sequential.reserve(table.RowCount());
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        // The rows cycle through a, b, c, d and e, so b, c and d are accepted.
        const auto value = row % 5;
        if (value == 1 || value == 2 || value == 3)
        {
            sequential.push_back(row);
        }
    }
    CHECK(parallel == sequential);
}

TEST_CASE("Cheaper predicates have a lower cost than string predicates", "[row_filter]")
{
    // Only the order of the costs matters, because the compiler uses it to order the children.
    const RowPredicate boolPred{
        std::in_place_type<BoolRowPredicate>,
        size_t{0},
        /*includeTrue=*/true,
        /*includeFalse=*/false
    };
    const RowPredicate timePred{std::in_place_type<TimeRangeRowPredicate>, size_t{0}, int64_t{0}, int64_t{1}};
    const RowPredicate numericPred{
        std::in_place_type<NumericRangeRowPredicate>, size_t{0}, std::optional<double>{0.0}, std::optional<double>{1.0}
    };
    const RowPredicate stringPred{
        std::in_place_type<TextRowPredicate>,
        size_t{0},
        TextRowPredicate::MatchFn{[](std::string_view) { return true; }},
    };

    const int boolCost = loglib::internal::EstimatedLeafCost(boolPred);
    const int timeCost = loglib::internal::EstimatedLeafCost(timePred);
    const int numericCost = loglib::internal::EstimatedLeafCost(numericPred);
    const int stringCost = loglib::internal::EstimatedLeafCost(stringPred);

    CHECK(boolCost < timeCost);
    CHECK(timeCost < numericCost);
    CHECK(numericCost < stringCost);
}

/**
 * Trees with an empty AND, an empty OR or a NOT without a child take the bitset path too. Each case has two real leaves
 * so that it does, and most use a row count that does not fill the last word of the bitset.
 */

TEST_CASE("The bitset path handles an empty AND inside an OR", "[row_filter]")
{
    // 100 rows leave the last word partly filled.
    const LogTable table = BuildEnumTable("category", {"a", "b", "c"}, 100);
    REQUIRE(table.RowCount() == 100);

    CompiledFilterExpression emptyAnd;
    emptyAnd.node = CompiledFilterExpression::And{};

    std::vector<CompiledFilterExpression> orChildren;
    orChildren.push_back(std::move(emptyAnd));
    // The two leaves make the tree take the bitset path.
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"b"}));
    const CompiledFilterExpression expr = MakeCompiledOr(std::move(orChildren));

    const std::vector<size_t> accepted = FilterAcceptedRows(table, expr);
    // An empty AND matches every row, and so does an OR that holds it.
    CHECK(accepted.size() == table.RowCount());
}

TEST_CASE("The bitset path handles an empty OR inside an OR", "[row_filter]")
{
    const LogTable table = BuildEnumTable("category", {"a", "b", "c"}, 100);

    CompiledFilterExpression emptyOr = MakeCompiledOr({});

    std::vector<CompiledFilterExpression> orChildren;
    orChildren.push_back(std::move(emptyOr));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"b"}));
    const CompiledFilterExpression expr = MakeCompiledOr(std::move(orChildren));

    const std::vector<size_t> accepted = FilterAcceptedRows(table, expr);
    // An empty OR matches no row, so the outer OR is left with the two leaves and accepts two thirds of the rows.
    std::vector<size_t> reference;
    for (size_t row = 0; row < table.RowCount(); ++row)
    {
        const size_t value = row % 3;
        if (value == 0 || value == 1)
        {
            reference.push_back(row);
        }
    }
    CHECK(accepted == reference);
}

TEST_CASE("The bitset path handles a NOT without a child inside an OR", "[row_filter]")
{
    const LogTable table = BuildEnumTable("category", {"a", "b", "c"}, 100);

    // Built by hand, because the compiler always gives a NOT a child.
    CompiledFilterExpression bareNullNot;
    bareNullNot.node = CompiledFilterExpression::Not{};

    std::vector<CompiledFilterExpression> orChildren;
    orChildren.push_back(std::move(bareNullNot));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"b"}));
    const CompiledFilterExpression expr = MakeCompiledOr(std::move(orChildren));

    const std::vector<size_t> accepted = FilterAcceptedRows(table, expr);
    // It matches every row, so the OR does too.
    CHECK(accepted.size() == table.RowCount());
}

TEST_CASE("The bitset path leaves no bit set past the last row", "[row_filter]")
{
    // Two full words and two bits. A bit set past the last row would be counted as a row.
    const LogTable table = BuildEnumTable("category", {"a", "b"}, 130);
    REQUIRE(table.RowCount() == 130);

    // The two values cover every row.
    std::vector<CompiledFilterExpression> orChildren;
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"b"}));
    const CompiledFilterExpression expr = MakeCompiledOr(std::move(orChildren));

    const std::vector<size_t> accepted = FilterAcceptedRows(table, expr);
    CHECK(accepted.size() == 130);
    // No index past the table.
    CHECK(accepted.back() == 129);
}

TEST_CASE("An empty table gives no rows", "[row_filter]")
{
    // A table without rows returns before either path runs.
    const LogTable table = BuildEnumTable("category", {"a", "b"}, 0);
    REQUIRE(table.RowCount() == 0);

    std::vector<CompiledFilterExpression> orChildren;
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"a"}));
    orChildren.push_back(CompiledEnumLeaf(table, 0, {"b"}));
    const CompiledFilterExpression expr = MakeCompiledOr(std::move(orChildren));
    REQUIRE_FALSE(AcceptsEverything(expr));

    const std::vector<size_t> accepted = FilterAcceptedRows(table, expr);
    CHECK(accepted.empty());
}

TEST_CASE("A selected value that no row had yet matches the rows added later", "[row_filter]")
{
    LogTable table = BuildEnumTable("category", {"info", "warn"}, 4);
    const EnumDictionary *dict = FindDictionary(table, "category");
    REQUIRE(dict != nullptr);
    // None of the selected values is in the dictionary yet.
    const std::vector<std::string_view> selected = {"debug"};
    const EnumRowPredicate predicate(0, selected, dict);
    CHECK_FALSE(predicate.IsFastPathArmed());
    CHECK_FALSE(predicate.MatchesRow(table, 0));

    KeyIndex &keys = table.Keys();
    auto source = MemorySource("");
    FileLineSource *sourcePtr = source.get();
    table.AddSource(std::move(source));
    AppendFixtureBatch(table, BuildEnumBatch(keys, *sourcePtr, "category", {"debug"}, 1, 1, false));
    REQUIRE(table.RowCount() == 5);

    CHECK(predicate.MatchesRow(table, 4));
    CHECK_FALSE(predicate.MatchesRow(table, 0));
}
