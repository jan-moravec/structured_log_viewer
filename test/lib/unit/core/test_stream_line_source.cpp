#include <loglib_test/common.hpp>

#include <loglib/core/bytes_producer.hpp>
#include <loglib/core/internal/memory_stats.hpp>
#include <loglib/core/stream_line_source.hpp>

#include <catch2/catch_all.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

using namespace loglib_test;

using loglib::StreamLineSource;

namespace
{

} // namespace

TEST_CASE("StreamLineSource: capability flags", "[stream_line_source]")
{
    StreamLineSource source(std::filesystem::path("stream.log"));

    CHECK(source.StableBytes().empty());
    CHECK(source.Path() == std::filesystem::path("stream.log"));
    CHECK(source.FirstAvailableLineId() == 1);
    CHECK(source.Size() == 0);
}

TEST_CASE("StreamLineSource: AppendLine assigns 1-based monotonic ids", "[stream_line_source]")
{
    StreamLineSource source(std::filesystem::path("s.log"));

    const size_t a = source.AppendLine("line a", "");
    const size_t b = source.AppendLine("line b", "");
    const size_t c = source.AppendLine("line c", "");

    CHECK(a == 1);
    CHECK(b == 2);
    CHECK(c == 3);
    CHECK(source.Size() == 3);

    CHECK(source.RawLine(1) == "line a");
    CHECK(source.RawLine(2) == "line b");
    CHECK(source.RawLine(3) == "line c");

    CHECK_THROWS_AS(source.RawLine(0), std::out_of_range);
    CHECK_THROWS_AS(source.RawLine(4), std::out_of_range);
}

TEST_CASE("StreamLineSource: ResolveOwned resolves per-line arenas", "[stream_line_source]")
{
    StreamLineSource source(std::filesystem::path("s.log"));

    // Per-line owned-bytes arena: the parser writes escape-decoded bytes
    // into a per-line scratch and stamps `OwnedString` payloads with
    // offsets into it. `StreamLineSource` stores that scratch verbatim.
    const std::string lineOneArena = "alphabeta";         // 0..4 = "alpha", 5..8 = "beta"
    const std::string lineTwoArena = "gammadeltaepsilon"; // 0..4 = "gamma", 5..9 = "delta", 10..16 = "epsilon"

    const size_t id1 = source.AppendLine("raw 1", lineOneArena);
    const size_t id2 = source.AppendLine("raw 2", lineTwoArena);

    CHECK(source.ResolveOwned(0, 5, id1) == "alpha");
    CHECK(source.ResolveOwned(5, 4, id1) == "beta");
    CHECK(source.ResolveOwned(0, 5, id2) == "gamma");
    CHECK(source.ResolveOwned(5, 5, id2) == "delta");
    CHECK(source.ResolveOwned(10, 7, id2) == "epsilon");

    // Resolving across line boundaries is not allowed: each id has its
    // own private arena.
    CHECK(source.ResolveOwned(0, 5, /*lineId=*/0).empty());
    CHECK(source.ResolveOwned(0, 5, /*lineId=*/3).empty());

    // Out-of-range payloads return an empty view, not a partial one.
    CHECK(source.ResolveOwned(0, 1024, id1).empty());
    CHECK(source.ResolveOwned(lineOneArena.size(), 1, id1).empty());
}

TEST_CASE("StreamLineSource: ResolveSlice resolves slices of the raw line", "[stream_line_source]")
{
    StreamLineSource source(std::filesystem::path("s.log"));
    const size_t id = source.AppendLine(R"({"msg":"hello"})", "");

    CHECK(source.ResolveSlice(8, 5, id) == "hello");
    CHECK_FALSE(source.SlicesOutliveRows());

    // A range past the end of the line, or a line that does not exist, gives an empty view and not a partial one.
    CHECK(source.ResolveSlice(8, 64, id).empty());
    CHECK(source.ResolveSlice(0, 1, id + 1).empty());
}

TEST_CASE("StreamLineSource: ReadBatch holds the lock for the reads of a chunk", "[stream_line_source]")
{
    StreamLineSource source(std::filesystem::path("s.log"));
    const size_t id = source.AppendLine("raw", "payload");

    std::atomic<bool> appended{false};
    std::thread writer;
    {
        const StreamLineSource::ReadBatch batch(&source);
        // A second batch for the same source on the same thread takes no second lock, and a null source is allowed.
        const StreamLineSource::ReadBatch nested(&source);
        const StreamLineSource::ReadBatch none(nullptr);

        CHECK(source.ResolveOwned(0, 7, id) == "payload");
        CHECK(source.ResolveSlice(0, 3, id) == "raw");
        CHECK(source.Size() == 1);

        writer = std::thread([&] {
            source.AppendLine("next", "");
            appended = true;
        });
        // The append waits for the batch to end.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK_FALSE(appended.load());
    }
    writer.join();
    CHECK(appended.load());
    CHECK(source.Size() == 2);
}

TEST_CASE("StreamLineSource: EvictBefore drops prefix lines", "[stream_line_source]")
{
    StreamLineSource source(std::filesystem::path("s.log"));

    source.AppendLine("a", "payloadA");
    source.AppendLine("b", "payloadB");
    source.AppendLine("c", "payloadC");
    source.AppendLine("d", "payloadD");
    REQUIRE(source.Size() == 4);

    source.EvictBefore(3);

    CHECK(source.FirstAvailableLineId() == 3);
    CHECK(source.Size() == 2);

    // Surviving lines still resolve correctly (raw text + owned arena).
    CHECK(source.RawLine(3) == "c");
    CHECK(source.RawLine(4) == "d");
    CHECK(source.ResolveOwned(0, 8, /*lineId=*/3) == "payloadC");
    CHECK(source.ResolveOwned(0, 8, /*lineId=*/4) == "payloadD");

    // Evicted ids no longer resolve.
    CHECK_THROWS_AS(source.RawLine(1), std::out_of_range);
    CHECK_THROWS_AS(source.RawLine(2), std::out_of_range);
    CHECK(source.ResolveOwned(0, 8, /*lineId=*/1).empty());
    CHECK(source.ResolveOwned(0, 8, /*lineId=*/2).empty());

    // New appends continue from where the counter left off.
    const size_t e = source.AppendLine("e", "");
    CHECK(e == 5);
    CHECK(source.RawLine(5) == "e");
    CHECK(source.Size() == 3);
}

TEST_CASE("StreamLineSource: EvictBefore with id <= FirstAvailableLineId is a no-op", "[stream_line_source]")
{
    StreamLineSource source(std::filesystem::path("s.log"));
    source.AppendLine("a", "");
    source.AppendLine("b", "");

    source.EvictBefore(1);
    CHECK(source.FirstAvailableLineId() == 1);
    CHECK(source.Size() == 2);

    source.EvictBefore(0);
    CHECK(source.FirstAvailableLineId() == 1);
    CHECK(source.Size() == 2);
}

TEST_CASE("StreamLineSource: EvictBefore beyond NextLineId clamps at the tail", "[stream_line_source]")
{
    StreamLineSource source(std::filesystem::path("s.log"));
    source.AppendLine("a", "");
    source.AppendLine("b", "");
    source.AppendLine("c", "");

    // Over-shoot: the call is accepted and drops everything, but the
    // first-available id stays at the next-id watermark so subsequent
    // appends pick up cleanly.
    source.EvictBefore(1000);
    CHECK(source.FirstAvailableLineId() == 4);
    CHECK(source.Size() == 0);

    const size_t next = source.AppendLine("d", "");
    CHECK(next == 4);
    CHECK(source.RawLine(4) == "d");
}

TEST_CASE("Retention bounds stay ordered", "[stream_line_source]")
{
    CHECK(loglib::MIN_RETENTION_LINES <= loglib::DEFAULT_RETENTION_LINES);
    CHECK(loglib::DEFAULT_RETENTION_LINES <= loglib::MAX_RETENTION_LINES);
}

TEST_CASE("StreamLineSource: OwnedMemoryBytes accounts for line text and per-line arenas", "[stream_line_source]")
{
    StreamLineSource emptySource(std::filesystem::path("s.log"));
    const size_t emptyBytes = loglib::internal::MemoryStats::StreamOwnedBytes(emptySource);

    StreamLineSource source(std::filesystem::path("s.log"));
    source.AppendLine(std::string(1024, 'a'), std::string(2048, 'b'));
    source.AppendLine(std::string(512, 'c'), std::string(256, 'd'));

    const size_t bytesAfter = loglib::internal::MemoryStats::StreamOwnedBytes(source);
    CHECK(bytesAfter > emptyBytes);
    // Lower bound: payload bytes alone (1024 + 2048 + 512 + 256 = 3840).
    CHECK(bytesAfter >= 3840);
}
