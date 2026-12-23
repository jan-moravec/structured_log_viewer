// Sort benchmarks: SortPermutationByColumn on the columns of a table, CompareRows as the comparator of a sort, and the
// first rows of a sorted order. Every order is checked outside the timed part. See CONTRIBUTING.md ## Benchmarking.
//
// The Enumeration cases use a column that is not a log level (region), so type detection cannot turn it into a Level
// column and change which comparison is measured. The Level cases give the column its type in the configuration.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include "table_inputs.hpp"
#include <loglib_test/row_compare_helpers.hpp>

#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/log_level.hpp>
#include <loglib/query/internal/row_compare.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>

#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numeric>
#include <span>
#include <string>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace bench
{

namespace
{

/**
 * SortPermutationByColumn over all rows of a MixedTable or a TableInput. After the timed part the permutation is
 * checked against CompareRows.
 */
template <typename Input>
void RegisterColumnSort(
    const Tier &tier,
    const std::shared_ptr<LazyInput<Input>> &table,
    const char *label,
    std::size_t column,
    bool ascending,
    std::size_t rows
)
{
    RegisterSmall(
        std::string("SortPermutationByColumn ") + label + (ascending ? " ascending" : " descending") + " over " +
            CountText(rows) + " rows",
        tier,
        [table, column, ascending, rows](benchmark::State &state) {
            const LogTable &logTable = *table->Get().table;
            std::vector<std::size_t> logRows(rows);
            std::iota(logRows.begin(), logRows.end(), std::size_t{0});
            std::vector<std::size_t> permutation;
            for (const auto _ : state)
            {
                permutation =
                    SortPermutationByColumn(logTable, std::span<const std::size_t>{logRows}, column, ascending);
                benchmark::DoNotOptimize(permutation);
            }
            bool ordered = permutation.size() == rows;
            for (std::size_t i = 1; ordered && i < permutation.size(); ++i)
            {
                const int order = CompareRows(logTable, logRows[permutation[i - 1]], logRows[permutation[i]], column);
                ordered = ascending ? order <= 0 : order >= 0;
            }
            if (!ordered)
            {
                Fail(state, "the permutation is not sorted");
                return;
            }
            SetThroughput(state, rows);
        }
    );
}

/**
 * The first count rows of a sort by one column, which is what a query with a limit needs. The rows must be in order
 * and the first one must be the row a plain scan finds.
 */
void RegisterTopRows(
    const Tier &tier, const SharedMixed &table, const char *label, std::size_t column, std::size_t count
)
{
    RegisterSmall(
        "Sorted top " + CountText(count) + " rows by " + label + " over " + CountText(tier.rows) + " rows",
        tier,
        [table, column, count](benchmark::State &state) {
            const MixedTable &fixture = table->Get();
            const LogTable &logTable = *fixture.table;
            std::vector<std::size_t> logRows(fixture.rows);
            std::iota(logRows.begin(), logRows.end(), std::size_t{0});
            std::vector<std::size_t> top;
            for (const auto _ : state)
            {
                top = SortPermutationWindowByColumn(
                    logTable, std::span<const std::size_t>{logRows}, column, true, 0, count
                );
                benchmark::DoNotOptimize(top);
            }
            std::size_t smallest = 0;
            for (std::size_t row = 1; row < fixture.rows; ++row)
            {
                if (CompareRows(logTable, row, smallest, column) < 0)
                {
                    smallest = row;
                }
            }
            bool ordered = top.size() == count && top.front() == smallest;
            for (std::size_t i = 1; ordered && i < top.size(); ++i)
            {
                ordered = CompareRows(logTable, top[i - 1], top[i], column) <= 0;
            }
            if (!ordered)
            {
                Fail(state, "the top rows are not the smallest rows in order");
                return;
            }
            SetThroughput(state, fixture.rows);
        }
    );
}

/** A shared table plus the scratch permutation a sort benchmark reuses. */
struct TableScratch
{
    SharedTable table;
    std::vector<std::size_t> indices;
};

/**
 * The formatting buffers that CompareRows wants. The comparators of the sorts below hold one, so timing a comparison
 * does not include looking up a buffer, as in a parallel sort whose workers each own one.
 */
struct ScratchHolder
{
    mutable loglib::internal::CompareScratch value;
};

/**
 * Sorts a fresh identity permutation with CompareRows each iteration; the reset is not timed. The sorted order is
 * checked after the timed part with inOrder(input, table, lhsRow, rhsRow).
 */
template <typename Compare, typename InOrder>
void RegisterCompareRowsSort(const std::string &name, const SharedTable &table, Compare compare, InOrder inOrder)
{
    RegisterLarge(
        name,
        FULL_TIER,
        LargeBenchmark<TableScratch, std::size_t>{
            .input = MakeLazy<TableScratch>([table] {
                auto scratch = std::make_unique<TableScratch>();
                scratch->table = table;
                scratch->indices.resize(ROW_COUNT);
                return scratch;
            }),
            .run =
                [compare](TableScratch &scratch) {
                    const TableInput &input = scratch.table->Get();
                    const LogTable &logTable = input.Table();
                    std::ranges::sort(scratch.indices, [&](std::size_t a, std::size_t b) {
                        return compare(input, logTable, a, b) < 0;
                    });
                    return scratch.indices.size();
                },
            .report =
                [inOrder](benchmark::State &state, TableScratch &scratch, const std::size_t & /*rows*/) {
                    const TableInput &input = scratch.table->Get();
                    for (std::size_t i = 1; i < scratch.indices.size(); ++i)
                    {
                        if (!inOrder(input, input.Table(), scratch.indices[i - 1], scratch.indices[i]))
                        {
                            Fail(state, "the sort did not produce ascending order");
                            return;
                        }
                    }
                    SetThroughput(state, ROW_COUNT);
                },
            .prepare = [](
                           TableScratch &scratch
                       ) { std::iota(scratch.indices.begin(), scratch.indices.end(), std::size_t{0}); },
        }
    );
}

/**
 * Registers SortPermutationByColumn over table. useEnumRank passes the enum rank of the table. A level column passes
 * none, because it reads its own rank cache.
 */
void RegisterSortPermutation(const std::string &name, const SharedTable &table, bool useEnumRank)
{
    RegisterSmall(name, FULL_TIER, [table, useEnumRank](benchmark::State &state) {
        const TableInput &input = table->Get();
        const LogTable &logTable = input.Table();
        std::vector<std::size_t> logRows(ROW_COUNT);
        std::iota(logRows.begin(), logRows.end(), std::size_t{0});
        std::vector<std::size_t> permutation;
        for (const auto _ : state)
        {
            permutation = SortPermutationByColumn(
                logTable,
                std::span<const std::size_t>{logRows},
                std::size_t{0},
                /*ascending=*/true,
                useEnumRank ? input.rank.get() : nullptr
            );
            benchmark::DoNotOptimize(permutation);
        }
        // Ascending order with an input-index tie-break (SortPermutationByColumn documents this stability).
        bool ordered = permutation.size() == ROW_COUNT;
        for (std::size_t i = 1; ordered && i < permutation.size(); ++i)
        {
            std::uint32_t lhsRank = 0;
            std::uint32_t rhsRank = 0;
            if (useEnumRank)
            {
                const auto lhsId = logTable.EnumValueIdAt(logRows[permutation[i - 1]], 0);
                const auto rhsId = logTable.EnumValueIdAt(logRows[permutation[i]], 0);
                if (!lhsId.has_value() || !rhsId.has_value())
                {
                    continue;
                }
                lhsRank = input.rank->RankOf(*lhsId);
                rhsRank = input.rank->RankOf(*rhsId);
            }
            else
            {
                const auto lhs = logTable.LevelAt(logRows[permutation[i - 1]], 0);
                const auto rhs = logTable.LevelAt(logRows[permutation[i]], 0);
                if (!lhs.has_value() || !rhs.has_value())
                {
                    continue;
                }
                lhsRank = static_cast<std::uint8_t>(*lhs);
                rhsRank = static_cast<std::uint8_t>(*rhs);
            }
            ordered = lhsRank <= rhsRank && (lhsRank != rhsRank || permutation[i - 1] < permutation[i]);
        }
        if (!ordered)
        {
            Fail(state, "the permutation is not sorted");
            return;
        }
        SetThroughput(state, ROW_COUNT);
    });
}

} // namespace

void RegisterSortBenchmarks()
{
    const SharedMixed full = SharedMixedTable(FULL_TIER);
    // A string sort takes about 3 microseconds a row, so it uses fewer rows to stay within the time of one benchmark.
    constexpr std::size_t STRING_SORT_ROWS = 250'000;
    RegisterColumnSort(FULL_TIER, full, "Time column", TIME_COLUMN, true, FULL_TIER.rows);
    RegisterColumnSort(FULL_TIER, full, "Time column", TIME_COLUMN, false, FULL_TIER.rows);
    RegisterColumnSort(FULL_TIER, full, "string column", MESSAGE_COLUMN, true, STRING_SORT_ROWS);
    RegisterColumnSort(FULL_TIER, full, "string column", MESSAGE_COLUMN, false, STRING_SORT_ROWS);

    RegisterColumnSort(FULL_TIER, full, "integer column", COUNT_COLUMN, true, FULL_TIER.rows);
    RegisterColumnSort(FULL_TIER, full, "integer column", COUNT_COLUMN, false, FULL_TIER.rows);
    RegisterColumnSort(FULL_TIER, full, "double column", RATIO_COLUMN, true, FULL_TIER.rows);
    RegisterTopRows(FULL_TIER, full, "Time column", TIME_COLUMN, 100);

    // The text table has a path column whose cells share a long prefix and a column with doubled spaces.
    const SharedMixed text = SharedTextTable(FULL_TIER);
    RegisterColumnSort(FULL_TIER, text, "string column with long common prefixes", PATH_COLUMN, true, FULL_TIER.rows);

    RegisterColumnSort(
        FULL_TIER, SharedRepeatedTextTable(), "string column with long texts that repeat", 0, true, ROW_COUNT
    );

    const SharedTable enumTable = SharedEnumTable();
    const SharedTable levelTable = SharedLevelTable();

    RegisterCompareRowsSort(
        "CompareRows enum sort over 1000000 rows",
        enumTable,
        [scratch = ScratchHolder{}](const TableInput &input, const LogTable &table, std::size_t a, std::size_t b) {
            return loglib::internal::CompareRows(table, a, b, 0, input.rank.get(), scratch.value);
        },
        [](const TableInput &input, const LogTable &table, std::size_t lhsRow, std::size_t rhsRow) {
            const auto lhs = table.EnumValueIdAt(lhsRow, 0);
            const auto rhs = table.EnumValueIdAt(rhsRow, 0);
            return !lhs.has_value() || !rhs.has_value() || input.rank->RankOf(*lhs) <= input.rank->RankOf(*rhs);
        }
    );

    RegisterSortPermutation("SortPermutationByColumn (parallel + pre-mat rank) over 1000000 rows", enumTable, true);

    // Level-column siblings of the enum benchmarks. They guard the pre-materialised uint8_t rank fast path in
    // SortPermutationByColumn and the CompareLevel -> LevelAt dispatch in CompareRows. The order checks
    // use LogLevel (canonical severity) rather than alphabetic rank.
    RegisterSortPermutation(
        "SortPermutationByColumn (parallel + pre-mat level rank) over 1000000 rows", levelTable, false
    );

    RegisterCompareRowsSort(
        "CompareRows level sort over 1000000 rows",
        levelTable,
        [scratch = ScratchHolder{}](const TableInput &, const LogTable &table, std::size_t a, std::size_t b) {
            // Level columns ignore the EnumSortRank argument; null matches a consumer that has not materialised any
            // rank table.
            return loglib::internal::CompareRows(table, a, b, 0, nullptr, scratch.value);
        },
        [](const TableInput &, const LogTable &table, std::size_t lhsRow, std::size_t rhsRow) {
            const auto lhs = table.LevelAt(lhsRow, 0);
            const auto rhs = table.LevelAt(rhsRow, 0);
            return !lhs.has_value() || !rhs.has_value() ||
                   static_cast<std::uint8_t>(*lhs) <= static_cast<std::uint8_t>(*rhs);
        }
    );

    // The smoke tier has one sort, on a smaller table.
    RegisterColumnSort(SMOKE_TIER, SharedMixedTable(SMOKE_TIER), "Time column", TIME_COLUMN, true, SMOKE_TIER.rows);
}

} // namespace bench
