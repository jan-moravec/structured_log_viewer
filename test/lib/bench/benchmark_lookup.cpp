// LogLine::Value benchmarks: a lookup by key name, by key id, on an enum-encoded value and on rows of a live stream.
// See CONTRIBUTING.md ## Benchmarking.

#include <loglib_test/parse_only.hpp>

#include "benchmark_common.hpp"
#include "benchmark_registry.hpp"
#include <loglib_test/fixture_params.hpp>
#include <loglib_test/format_specs.hpp>
#include <loglib_test/log_line_debug.hpp>
#include <loglib_test/sources.hpp>

#include <loglib/core/compact_log_value.hpp>
#include <loglib/core/enum_dictionary.hpp>
#include <loglib/core/key_index.hpp>
#include <loglib/core/log_line.hpp>
#include <loglib/core/log_value.hpp>
#include <loglib/core/stream_line_source.hpp>

#include <test_common/log_format.hpp>
#include <test_common/log_generator.hpp>

#include <benchmark/benchmark.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace loglib;
using namespace loglib_test;
using test_common::GenerateRandomLogRecords;

namespace bench
{

namespace
{

constexpr std::size_t SMALL_FILE_RECORDS = 10'000;

// NOLINTNEXTLINE(bugprone-throwing-static-initialization)
const std::array<std::string, 5> LOOKUP_KEYS = {"timestamp", "level", "message", "thread_id", "component"};

/** A parsed small file that the lookup benchmarks read. */
struct ParsedInput
{
    std::unique_ptr<GeneratedLogFile> file;
    ParseResult result;
    std::array<KeyId, 5> keyIds{};
    KeyId levelKey = INVALID_KEY_ID;
};

std::unique_ptr<ParsedInput> ParseFixture(std::size_t records, const char *fileName)
{
    auto input = std::make_unique<ParsedInput>();
    input->file = std::make_unique<GeneratedLogFile>(
        fileName,
        GenerateRandomLogRecords(records, LARGE_FIXTURE_SEED, DeterministicBenchmarkTimestamps()),
        test_common::JsonLines()
    );
    input->result = ParsePath(JsonSpec(), input->file->Path());
    if (!input->result.errors.empty() || input->result.data.Lines().size() != input->file->RecordCount())
    {
        throw std::runtime_error("the JSON fixture did not parse");
    }
    for (std::size_t i = 0; i < LOOKUP_KEYS.size(); ++i)
    {
        input->keyIds[i] = input->result.data.Keys().Find(LOOKUP_KEYS[i]);
        if (input->keyIds[i] == INVALID_KEY_ID)
        {
            throw std::runtime_error("the JSON fixture lacks a key");
        }
    }
    input->levelKey = input->result.data.Keys().Find("level");
    return input;
}

/**
 * Pre-encodes level as DictRef so each Value lookup resolves through the registry; the gap to the KeyId path is the
 * lookup cost.
 */
std::unique_ptr<ParsedInput> ParseFixtureWithDictRefLevel()
{
    auto input = ParseFixture(SMALL_FILE_RECORDS, "bench_json_dictref.jsonl");
    LogData &data = input->result.data;
    EnumDictionary &dict = data.EnumDictionaries().GetOrInsert(input->levelKey);
    std::vector<std::pair<std::size_t, EnumValueId>> rowDictRefs;
    rowDictRefs.reserve(data.Lines().size());
    for (std::size_t i = 0; i < data.Lines().size(); ++i)
    {
        const LogValue v = data.Lines()[i].Value(input->levelKey);
        if (auto sv = AsStringView(v); sv.has_value())
        {
            const EnumValueId vid = dict.Insert(*sv);
            if (vid != INVALID_ENUM_VALUE_ID)
            {
                rowDictRefs.emplace_back(i, vid);
            }
        }
    }
    for (auto &[rowIdx, vid] : rowDictRefs)
    {
        *data.Lines()[rowIdx].FindCompactMutable(input->levelKey) =
            CompactLogValue::MakeDictRef(vid).WithKey(input->levelKey);
    }
    return input;
}

/** Walks every key of every line and counts the matches; fn(line) returns how many values it found. */
template <typename Walk>
void RunLookupBenchmark(benchmark::State &state, std::span<const LogLine> lines, std::size_t keysPerLine, Walk walk)
{
    std::size_t hits = 0;
    for (const auto _ : state)
    {
        hits = 0;
        for (const LogLine &line : lines)
        {
            hits += walk(line);
        }
        benchmark::DoNotOptimize(hits);
    }
    if (hits == 0)
    {
        Fail(state, "no lookup found a value");
        return;
    }
    SetThroughput(state, lines.size() * keysPerLine);
}

/** Rows that came from a StreamLineSource. Their strings sit in the source, behind its lock, and not in a mapped file.
 */
struct StreamRows
{
    StreamLineSource source{std::filesystem::path("bench_stream_rows")};
    std::vector<LogLine> lines;
    std::array<KeyId, 5> keyIds{};
};

std::unique_ptr<StreamRows> MakeStreamRows()
{
    auto rows = std::make_unique<StreamRows>();
    KeyIndex keys;
    for (std::size_t i = 0; i < LOOKUP_KEYS.size(); ++i)
    {
        rows->keyIds[i] = keys.GetOrInsert(LOOKUP_KEYS[i]);
    }
    rows->lines.reserve(SMALL_FILE_RECORDS);
    for (std::size_t row = 0; row < SMALL_FILE_RECORDS; ++row)
    {
        // The keys are timestamp, level, message, thread_id and component. All but thread_id are strings.
        const std::array<std::string, 5> texts = {
            "2026-01-01T00:00:00.000Z",
            "info",
            "request handled for user " + std::to_string(row),
            "",
            "api",
        };
        std::string arena;
        std::vector<CompactLogValue> values;
        for (std::size_t i = 0; i < texts.size(); ++i)
        {
            if (i == 3)
            {
                values.push_back(
                    CompactLogValue::MakeInt64(static_cast<std::int64_t>(row % 16)).WithKey(rows->keyIds[i])
                );
                continue;
            }
            values.push_back(
                CompactLogValue::MakeOwnedString(arena.size(), static_cast<std::uint32_t>(texts[i].size()))
                    .WithKey(rows->keyIds[i])
            );
            arena += texts[i];
        }
        const std::size_t lineId = rows->source.AppendLine("raw line", std::move(arena));
        rows->lines.emplace_back(std::move(values), rows->source, lineId);
    }
    return rows;
}

void RegisterValueBenchmarks()
{
    const auto plainInput =
        MakeLazy<ParsedInput>([] { return ParseFixture(SMALL_FILE_RECORDS, "bench_json_lookup.jsonl"); });
    const auto dictRefInput = MakeLazy<ParsedInput>(ParseFixtureWithDictRefLevel);

    // LogLine::Value micro-benchmarks: slow path (key string -> KeyIndex -> KeyId) vs. fast path (cached
    // KeyId) vs. the enum-encoded path. The file is parsed once outside the timed part, so the timed loop measures
    // lookup cost only. One iteration looks up every key of every line.
    RegisterSmall("LogLine::Value(string) - slow path", FULL_TIER, [plainInput](benchmark::State &state) {
        const LogData &data = plainInput->Get().result.data;
        RunLookupBenchmark(state, data.Lines(), LOOKUP_KEYS.size(), [&data](const LogLine &line) {
            std::size_t found = 0;
            for (const std::string &key : LOOKUP_KEYS)
            {
                found += !std::holds_alternative<std::monostate>(loglib_test::ValueByName(line, data.Keys(), key));
            }
            return found;
        });
    });

    RegisterSmall("LogLine::Value(KeyId) - fast path", FULL_TIER, [plainInput](benchmark::State &state) {
        const ParsedInput &input = plainInput->Get();
        RunLookupBenchmark(state, input.result.data.Lines(), input.keyIds.size(), [&input](const LogLine &line) {
            std::size_t found = 0;
            for (const KeyId id : input.keyIds)
            {
                found += !std::holds_alternative<std::monostate>(line.Value(id));
            }
            return found;
        });
    });

    // The same lookups on rows from a live stream, whose strings resolve through the source's lock.
    const auto streamInput = MakeLazy<StreamRows>(MakeStreamRows);
    RegisterSmall("LogLine::Value(KeyId) - stream rows", FULL_TIER, [streamInput](benchmark::State &state) {
        const StreamRows &input = streamInput->Get();
        RunLookupBenchmark(state, input.lines, input.keyIds.size(), [&input](const LogLine &line) {
            std::size_t found = 0;
            for (const KeyId id : input.keyIds)
            {
                found += !std::holds_alternative<std::monostate>(line.Value(id));
            }
            return found;
        });
    });

    RegisterSmall("LogLine::Value(KeyId) - DictRef path", FULL_TIER, [dictRefInput](benchmark::State &state) {
        const ParsedInput &input = dictRefInput->Get();
        RunLookupBenchmark(state, input.result.data.Lines(), 1, [&input](const LogLine &line) {
            return static_cast<std::size_t>(!std::holds_alternative<std::monostate>(line.Value(input.levelKey)));
        });
    });
}

/**
 * Allocation footprint and string_view fast-path fraction. We don't override global operator new (it interacts
 * badly with TBB workers); instead we count the observable structural cost of a parse: one heap-allocated vector per
 * line, one owned-string allocation per value holding a std::string, zero for values holding a std::string_view.
 * The compact slot's tag is inspected without materialising a LogValue (which would always allocate a
 * std::string for the slow path). The fast-path fraction has to stay above zero or the parser regressed to an
 * all-owned-string regime. The timed part is the classification walk.
 */
void RegisterAllocationBenchmark()
{
    const auto input = MakeLazy<ParsedInput>([] { return ParseFixture(1'000, "bench_json_alloc.jsonl"); });
    RegisterSmall(
        "Allocation footprint and string_view fast-path fraction", FULL_TIER, [input](benchmark::State &state) {
            const LogData &data = input->Get().result.data;
            std::size_t totalValues = 0;
            std::size_t sliceValues = 0;
            std::size_t ownedStringValues = 0;
            std::size_t dictRefValues = 0;
            for (const auto _ : state)
            {
                totalValues = sliceValues = ownedStringValues = dictRefValues = 0;
                for (const LogLine &line : data.Lines())
                {
                    for (std::size_t i = 0; i < data.Keys().Size(); ++i)
                    {
                        const auto id = static_cast<KeyId>(i);
                        const CompactLogValue *compact = line.FindCompact(id);
                        if (compact != nullptr && compact->tag == CompactTag::Slice)
                        {
                            ++sliceValues;
                            ++totalValues;
                        }
                        else if (compact != nullptr && compact->tag == CompactTag::OwnedString)
                        {
                            ++ownedStringValues;
                            ++totalValues;
                        }
                        else if (line.EnumValueIdOf(id).has_value())
                        {
                            ++dictRefValues;
                            ++totalValues;
                        }
                        else if (!std::holds_alternative<std::monostate>(line.Value(id)))
                        {
                            ++totalValues;
                        }
                    }
                }
                benchmark::DoNotOptimize(totalValues);
            }
            if (sliceValues == 0)
            {
                Fail(state, "no value took the string_view fast path");
                return;
            }
            const std::size_t totalStringValues = sliceValues + ownedStringValues + dictRefValues;
            state.counters["lines"] = static_cast<double>(data.Lines().size());
            state.counters["values"] = static_cast<double>(totalValues);
            state.counters["Slice"] = static_cast<double>(sliceValues);
            state.counters["OwnedString"] = static_cast<double>(ownedStringValues);
            state.counters["DictRef"] = static_cast<double>(dictRefValues);
            state.counters["fast_path_fraction_pct"] =
                100.0 * static_cast<double>(sliceValues) / static_cast<double>(totalStringValues);
            // One vector heap allocation per line (the compact-pair vector), plus zero per owned string: those are
            // coalesced in the FileLineSource arena after the stream.
            state.counters["allocation_upper_bound"] = static_cast<double>(data.Lines().size());
        }
    );
}

} // namespace

void RegisterLookupBenchmarks()
{
    RegisterValueBenchmarks();
    RegisterAllocationBenchmark();
}

} // namespace bench
