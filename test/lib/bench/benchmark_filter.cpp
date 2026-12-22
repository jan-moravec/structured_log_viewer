// Filter benchmarks: row predicates walked over a table, and FilterAcceptedRows with one leaf or a tree of them:
// regular expressions, contains and ranges. The accepted rows are checked against plain reads outside the timed part.
// See CONTRIBUTING.md ## Benchmarking.

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include "table_inputs.hpp"
#include <loglib_test/filters.hpp>

#include <loglib/config/filter_expression.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/query/filter_compile.hpp>
#include <loglib/query/row_filter.hpp>
#include <loglib/table/log_table.hpp>

#include <benchmark/benchmark.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;

namespace bench
{

namespace
{

constexpr std::string_view CASE_SENSITIVE_PATTERN = "timeout after \\d+ ms";
constexpr std::string_view CASE_INSENSITIVE_PATTERN = "(?i)TIMEOUT after \\d+ MS";

/**
 * A filter with one leaf, compiled and run over the whole table. The accepted rows must be as many as expected counts
 * with plain reads, outside the timed part.
 */
template <typename Expected>
void RegisterLeafFilter(
    const Tier &tier,
    const SharedMixed &table,
    const std::string &label,
    const FilterCondition &rule,
    const Expected &expected
)
{
    RegisterSmall(
        label + " over " + CountText(tier.rows) + " rows", tier, [table, rule, expected](benchmark::State &state) {
            const MixedTable &fixture = table->Get();
            const LogTable &logTable = *fixture.table;
            FilterExpression expression;
            expression.node = FilterExpression::Leaf{rule};
            const CompiledFilterExpression compiled = CompileFilter(expression, logTable);
            std::size_t accepted = 0;
            for (const auto _ : state)
            {
                std::vector<std::size_t> rows = FilterAcceptedRows(logTable, compiled);
                accepted = rows.size();
                benchmark::DoNotOptimize(rows);
            }
            const std::size_t wanted = expected(fixture);
            if (accepted != wanted || accepted == 0 || accepted >= fixture.rows)
            {
                Fail(
                    state,
                    "the filter accepted " + std::to_string(accepted) + " rows, expected " + std::to_string(wanted)
                );
                return;
            }
            SetThroughput(state, fixture.rows);
            state.counters["accepted"] = static_cast<double>(accepted);
        }
    );
}

/** A regular expression on the message of the mixed table. It matches the timeout rows. */
FilterCondition MessageRegex(std::string_view pattern)
{
    return FilterCondition{
        .columnKeys = {"message"},
        .test = TextCondition{.match = TextMatch::RegularExpression, .pattern = std::string(pattern)},
    };
}

/** The number of rows whose value of type T in a column satisfies accept, from plain reads. */
template <typename T, typename Accept>
std::size_t CountRows(const MixedTable &fixture, std::size_t column, Accept accept)
{
    std::size_t count = 0;
    for (std::size_t row = 0; row < fixture.rows; ++row)
    {
        count += accept(std::get<T>(fixture.table->ValueAt(row, column))) ? 1U : 0U;
    }
    return count;
}

/** The number of rows a predicate accepts. */
template <typename Predicate> std::size_t CountAccepted(const LogTable &table, const Predicate &predicate)
{
    std::size_t hits = 0;
    for (std::size_t row = 0; row < ROW_COUNT; ++row)
    {
        if (predicate.MatchesRow(table, row))
        {
            ++hits;
        }
    }
    return hits;
}

/** Checks that a predicate accepted some of the rows and not all of them, and reports the counters. */
void ReportAccepted(benchmark::State &state, std::size_t accepted)
{
    if (accepted == 0 || accepted >= ROW_COUNT)
    {
        Fail(state, "the predicate accepted none or all of the rows");
        return;
    }
    SetThroughput(state, ROW_COUNT);
    state.counters["accepted"] = static_cast<double>(accepted);
}

/** Registers FilterAcceptedRows over a tree that makeExpression builds from the enum table. */
template <typename MakeExpression>
void RegisterFilterAcceptedRows(
    const std::string &name, const SharedTable &table, MakeExpression makeExpression, bool expectAny
)
{
    RegisterSmall(name, FULL_TIER, [table, makeExpression, expectAny](benchmark::State &state) {
        const TableInput &input = table->Get();
        const LogTable &logTable = input.Table();
        const CompiledFilterExpression expr = makeExpression(logTable, input.dict);
        std::size_t accepted = 0;
        std::vector<std::size_t> result;
        for (const auto _ : state)
        {
            result = FilterAcceptedRows(logTable, expr);
            accepted = result.size();
            benchmark::DoNotOptimize(result);
        }
        if (expectAny ? (accepted == 0 || accepted >= ROW_COUNT) : accepted != 0)
        {
            Fail(state, "the filter accepted an unexpected number of rows");
            return;
        }
        SetThroughput(state, ROW_COUNT);
        state.counters["accepted"] = static_cast<double>(accepted);
    });
}

} // namespace

void RegisterFilterBenchmarks()
{
    const SharedMixed full = SharedMixedTable(FULL_TIER);
    const auto timeoutRows = [](const MixedTable &fixture) { return fixture.timeoutRows; };
    RegisterLeafFilter(
        FULL_TIER, full, "Regex filter, case-sensitive,", MessageRegex(CASE_SENSITIVE_PATTERN), timeoutRows
    );
    RegisterLeafFilter(
        FULL_TIER, full, "Regex filter, case-insensitive,", MessageRegex(CASE_INSENSITIVE_PATTERN), timeoutRows
    );

    // Contains on the column with doubled spaces: the filter must still find the timeout rows. Half of the cells need
    // their whitespace collapsed first.
    const FilterCondition contains{
        .columnKeys = {"spaced"},
        .test = TextCondition{.match = TextMatch::Contains, .pattern = "timeout after"},
    };
    RegisterLeafFilter(
        FULL_TIER, SharedTextTable(FULL_TIER), "Contains filter on cells with doubled spaces", contains, timeoutRows
    );

    // The same Contains filter on rows of a live stream, whose cells resolve through the stream source.
    const FilterCondition streamContains{
        .columnKeys = {"message"},
        .test = TextCondition{.match = TextMatch::Contains, .pattern = "timeout after"},
    };
    RegisterLeafFilter(
        FULL_TIER,
        SharedStreamTable(FULL_TIER),
        "Contains filter on stream rows",
        streamContains,
        [](const MixedTable &fixture) { return fixture.timeoutRows; }
    );

    // The Time range covers the middle quarter of the day the times are spread over. The counts come from plain reads.
    constexpr std::int64_t DAY_START_MICROS = std::int64_t{1767225600} * 1'000'000;
    constexpr std::int64_t HOUR_MICROS = std::int64_t{3600} * 1'000'000;
    constexpr std::int64_t RANGE_BEGIN_MICROS = DAY_START_MICROS + (6 * HOUR_MICROS);
    constexpr std::int64_t RANGE_END_MICROS = DAY_START_MICROS + (12 * HOUR_MICROS);
    const FilterCondition timeRange{
        .columnKeys = {"time"},
        .test = TimeCondition{.begin = RANGE_BEGIN_MICROS, .end = RANGE_END_MICROS},
    };
    RegisterLeafFilter(FULL_TIER, full, "Time range filter", timeRange, [](const MixedTable &fixture) {
        return CountRows<TimeStamp>(fixture, TIME_COLUMN, [](const TimeStamp &value) {
            const std::int64_t micros = value.time_since_epoch().count();
            return micros >= RANGE_BEGIN_MICROS && micros <= RANGE_END_MICROS;
        });
    });

    const FilterCondition integerRange{
        .columnKeys = {"count"},
        .test = NumberCondition{.min = 250'000.0, .max = 500'000.0},
    };
    RegisterLeafFilter(FULL_TIER, full, "Integer range filter", integerRange, [](const MixedTable &fixture) {
        return CountRows<std::int64_t>(fixture, COUNT_COLUMN, [](std::int64_t value) {
            return value >= 250'000 && value <= 500'000;
        });
    });

    const FilterCondition doubleRange{.columnKeys = {"ratio"}, .test = NumberCondition{.min = 100.0, .max = 400.0}};
    RegisterLeafFilter(FULL_TIER, full, "Double range filter", doubleRange, [](const MixedTable &fixture) {
        return CountRows<double>(fixture, RATIO_COLUMN, [](double value) { return value >= 100.0 && value <= 400.0; });
    });

    const SharedTable enumTable = SharedEnumTable();
    const SharedTable stringTable = SharedStringTable();

    RegisterSmall("EnumRowPredicate over 1000000 rows", FULL_TIER, [enumTable](benchmark::State &state) {
        const TableInput &input = enumTable->Get();
        const std::vector<std::string> selectedOwned = {"warn", "error"};
        std::vector<std::string_view> selected(selectedOwned.begin(), selectedOwned.end());
        const EnumRowPredicate predicate(0, selected, input.dict);
        if (!predicate.IsFastPathArmed())
        {
            Fail(state, "the enum fast path is not armed");
            return;
        }
        std::size_t accepted = 0;
        for (const auto _ : state)
        {
            accepted = CountAccepted(input.Table(), predicate);
            benchmark::DoNotOptimize(accepted);
        }
        ReportAccepted(state, accepted);
    });

    // Naive substring matcher; mirrors the cheapest callback the GUI ever installs (the Contains match type
    // without case-folding). Captured by value so the predicate owns its own state.
    RegisterLarge(
        "TextRowPredicate over 1000000 rows",
        FULL_TIER,
        LargeBenchmark<TableInput, std::size_t>{
            .input = stringTable,
            .run =
                [](TableInput &input) {
                    const std::string needle = "user-id";
                    // clang-tidy mistakes the lambda's implicit copy constructor (which allocates when duplicating the
                    // captured std::string) for an exception escaping the call operator; the operator only does a
                    // string_view::contains.
                    const TextRowPredicate predicate(
                        0,
                        // NOLINTNEXTLINE(bugprone-exception-escape)
                        [needle](std::string_view slot) { return slot.contains(needle); }
                    );
                    std::size_t accepted = CountAccepted(input.Table(), predicate);
                    benchmark::DoNotOptimize(accepted);
                    return accepted;
                },
            .report = [](benchmark::State &state,
                         TableInput & /*input*/,
                         const std::size_t &accepted) { ReportAccepted(state, accepted); },
        }
    );

    RegisterFilterAcceptedRows(
        "FilterAcceptedRows (parallel) over 1000000 rows",
        enumTable,
        [](const LogTable &table, const EnumDictionary *) { return CompiledEnumLeaf(table, 0, {"warn", "error"}); },
        /*expectAny=*/true
    );

    // Boolean-expression benchmarks: FilterAcceptedRows on trees more interesting than a single leaf.
    //
    // 1. Deep AND -- four enum leaves conjoined. This is what "multiple simple filters" produce; the visit path
    //    evaluates it row by row with a natural short-circuit at the first rejecting leaf, which is why
    //    ShouldUseBitsetPath deliberately leaves flat And trees alone no matter how many leaves they carry. The
    //    four canonical values are disjoint, so no row is accepted; the purpose is timing shape, not the count.
    RegisterFilterAcceptedRows(
        "FilterAcceptedRows AND(4 enum leaves) over 1000000 rows",
        enumTable,
        [](const LogTable &table, const EnumDictionary *) {
            std::vector<CompiledFilterExpression> children;
            children.push_back(CompiledEnumLeaf(table, 0, {"info"}));
            children.push_back(CompiledEnumLeaf(table, 0, {"warn"}));
            children.push_back(CompiledEnumLeaf(table, 0, {"error"}));
            children.push_back(CompiledEnumLeaf(table, 0, {"debug"}));
            CompiledFilterExpression expr;
            CompiledFilterExpression::And andNode;
            andNode.children = std::move(children);
            expr.node = std::move(andNode);
            expr.referencedColumns.push_back(0);
            return expr;
        },
        /*expectAny=*/false
    );

    // 2. AND(OR, NOT) -- the shape a level in {...} AND NOT path:health query compiles to. It has both Or and
    //    Not, so the bitset-materialisation heuristic in FilterAcceptedRows engages: each unique leaf becomes a
    //    RowBitset, then the tree collapses via word-parallel & / | / ~. Here: (region in {warn, error,
    //    debug}) AND NOT region=debug.
    RegisterFilterAcceptedRows(
        "FilterAcceptedRows AND(OR, NOT) [bitset path] over 1000000 rows",
        enumTable,
        [](const LogTable &table, const EnumDictionary *) {
            std::vector<CompiledFilterExpression> orChildren;
            orChildren.push_back(CompiledEnumLeaf(table, 0, {"warn"}));
            orChildren.push_back(CompiledEnumLeaf(table, 0, {"error"}));
            orChildren.push_back(CompiledEnumLeaf(table, 0, {"debug"}));
            CompiledFilterExpression orExpr;
            CompiledFilterExpression::Or orNode;
            orNode.children = std::move(orChildren);
            orExpr.node = std::move(orNode);
            orExpr.referencedColumns.push_back(0);

            CompiledFilterExpression notExpr;
            notExpr.node = CompiledFilterExpression::Not{CompiledEnumLeaf(table, 0, {"debug"})};
            notExpr.referencedColumns.push_back(0);

            std::vector<CompiledFilterExpression> andChildren;
            andChildren.push_back(std::move(orExpr));
            andChildren.push_back(std::move(notExpr));
            CompiledFilterExpression expr;
            CompiledFilterExpression::And andNode;
            andNode.children = std::move(andChildren);
            expr.node = std::move(andNode);
            expr.referencedColumns.push_back(0);
            return expr;
        },
        /*expectAny=*/true
    );

    // The smoke tier has one filter, on a smaller table.
    RegisterLeafFilter(
        SMOKE_TIER,
        SharedMixedTable(SMOKE_TIER),
        "Regex filter, case-sensitive,",
        MessageRegex(CASE_SENSITIVE_PATTERN),
        timeoutRows
    );
}

} // namespace bench
